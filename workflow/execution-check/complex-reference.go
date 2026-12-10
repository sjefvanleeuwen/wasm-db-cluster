// Run from the pinned GoBPM checkout. The Go engine stays outside RaftDB.
package main

import (
	"context"
	"fmt"
	"log"
	"sync/atomic"
	"time"

	"github.com/dr-dobermann/gobpm/pkg/model/activities"
	"github.com/dr-dobermann/gobpm/pkg/model/data"
	"github.com/dr-dobermann/gobpm/pkg/model/events"
	"github.com/dr-dobermann/gobpm/pkg/model/flow"
	"github.com/dr-dobermann/gobpm/pkg/model/foundation"
	"github.com/dr-dobermann/gobpm/pkg/model/gateways"
	"github.com/dr-dobermann/gobpm/pkg/model/process"
	"github.com/dr-dobermann/gobpm/pkg/model/service"
	"github.com/dr-dobermann/gobpm/pkg/model/service/gooper"
	"github.com/dr-dobermann/gobpm/pkg/thresher"
)

func checked[T any](value T, err error) T {
	if err != nil {
		log.Fatal(err)
	}
	return value
}

func task(name string, action func(context.Context) error) *activities.ServiceTask {
	op := checked(gooper.New(name, func(ctx context.Context, _ service.DataReader, _ *data.ItemDefinition) (*data.ItemDefinition, error) {
		return nil, action(ctx)
	}))
	return checked(activities.NewServiceTask(name, op, activities.WithoutParams(), foundation.WithID(name)))
}

func link(source flow.SequenceSource, target flow.SequenceTarget) {
	checked(flow.Link(source, target))
}

func waitForToken(ctx context.Context, instance *thresher.InstanceHandle, node string) error {
	refresh := time.NewTicker(time.Millisecond)
	defer refresh.Stop()
	for {
		for _, token := range instance.Tokens() {
			if token.NodeID == node {
				return nil
			}
		}
		select {
		case <-ctx.Done():
			return fmt.Errorf("waiting for token at %s: %w", node, ctx.Err())
		case <-refresh.C:
		}
	}
}

func run(ctx context.Context) error {
	if err := data.CreateDefaultStates(); err != nil {
		return err
	}
	model := checked(process.New("two of three"))
	start := checked(events.NewStartEvent("start"))
	fork := checked(gateways.NewParallelGateway())
	join := checked(gateways.NewComplexGateway(
		foundation.WithID("quorum"), gateways.WithDirection(gateways.Converging),
		gateways.WithActivationThreshold(2),
	))
	end := checked(events.NewEndEvent("reached"))
	approval := make([]chan struct{}, 3)
	var releases atomic.Int32
	var routes atomic.Int32
	routed := make(chan int32, 3)
	route := task("route", func(context.Context) error {
		routes.Add(1)
		routed <- releases.Load()
		return nil
	})
	for _, node := range []flow.Element{start, fork, join, route, end} {
		if err := model.Add(node); err != nil {
			return err
		}
	}
	link(start, fork)
	link(join, route)
	link(route, end)
	for index := range approval {
		gate := make(chan struct{})
		approval[index] = gate
		approve := task(fmt.Sprintf("approve-%d", index+1), func(ctx context.Context) error {
			select {
			case <-ctx.Done():
				return ctx.Err()
			case <-gate:
				releases.Add(1)
				return nil
			}
		})
		if err := model.Add(approve); err != nil {
			return err
		}
		link(fork, approve)
		link(approve, join)
	}
	engine := checked(thresher.New("reference"))
	checked(engine.RegisterProcess(model))
	if err := engine.Run(ctx); err != nil {
		return err
	}
	instance := checked(engine.StartLatest(model.ID()))
	close(approval[0])
	if err := waitForToken(ctx, instance, "quorum"); err != nil {
		return err
	}
	if routes.Load() != 0 {
		return fmt.Errorf("first arrival must be held")
	}
	fmt.Println("one approval: token held at quorum")
	close(approval[1])
	select {
	case count := <-routed:
		if count != 2 {
			return fmt.Errorf("route fired with %d approvals, want 2", count)
		}
	case <-ctx.Done():
		return fmt.Errorf("second arrival did not activate quorum: %w", ctx.Err())
	}
	fmt.Println("two approvals: quorum routed once")
	close(approval[2])
	state, err := instance.WaitCompletion(ctx)
	if err != nil {
		return err
	}
	if state != thresher.StateCompleted || len(instance.Tokens()) != 0 || routes.Load() != 1 {
		return fmt.Errorf("expected completion and no extra route after the third arrival, got %s", state)
	}
	fmt.Println("three approvals: remaining token consumed, process completed")
	return nil
}

func main() {
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	if err := run(ctx); err != nil {
		log.Fatal(err)
	}
}
