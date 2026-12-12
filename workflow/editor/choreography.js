'use strict';

const BpmnEditorChoreography = (() => {
  const { MODEL, BPMNDI, DC, attribute, bounds, child, children, create, resolve, resolveImported, importPath,
    setNumbers, reindex } = BpmnEditorDocument;
  const id = node => attribute(node, 'id');
  const name = node => attribute(node, 'name') || id(node);
  const local = (node, kind) => node?.namespaceURI === MODEL && node.localName === kind;
  const isTask = node => local(node, 'choreographyTask');
  const isSub = node => local(node, 'subChoreography');
  const isCall = node => local(node, 'callChoreography');
  const isGlobal = node => local(node, 'globalChoreographyTask');
  const isScope = node => local(node, 'choreography') || isSub(node);
  const isActivity = node => isTask(node) || isSub(node) || isCall(node);
  const isGateway = node => node?.namespaceURI === MODEL && node.localName.endsWith('Gateway');
  const expanded = entry => (isSub(entry.model) || isCall(entry.model)) && ['true', '1'].includes(attribute(entry.element, 'isExpanded'));
  const member = (document, node, key) => resolve(document, node, attribute(node, key));
  const refs = (document, node, key) => children(node, MODEL, key).map(ref => resolve(document, ref, ref.textContent));

  function membersFor(document, owner) {
    return isSub(owner) ? refs(document, owner, 'participantRef').filter(node => local(node, 'participant')) : children(owner, MODEL, 'participant');
  }

  function multiplicity(participant) {
    const cardinality = child(participant, MODEL, 'participantMultiplicity');
    return { minimum: attribute(cardinality, 'minimum').trim() || '0', maximum: cardinality ? attribute(cardinality, 'maximum').trim() : '1' };
  }

  function verifyMultiplicity(value) {
    const integer = number => /^[+-]?[0-9]+$/.test(number) && Number(number) >= 0 && Number(number) <= 2147483647;
    if (!integer(value.minimum) || value.maximum !== '' &&
        (!integer(value.maximum) || Number(value.maximum) < Math.max(1, Number(value.minimum))))
      throw new Error('Use a nonnegative minimum and a maximum at least as large as the minimum and at least one. Leave the maximum blank for no limit.');
  }

  function writeMultiplicity(participant, value) {
    const previous = multiplicity(participant);
    if (!value || Number(previous.minimum) === Number(value.minimum) &&
        (previous.maximum === value.maximum || previous.maximum && value.maximum && Number(previous.maximum) === Number(value.maximum))) return;
    const existing = child(participant, MODEL, 'participantMultiplicity');
    const target = existing ?? participant.appendChild(create(participant, MODEL, 'bpmn', 'participantMultiplicity'));
    if (Number(previous.minimum) !== Number(value.minimum)) target.setAttribute('minimum', String(Number(value.minimum)));
    if (value.maximum === '') target.removeAttribute('maximum');
    else target.setAttribute('maximum', String(Number(value.maximum)));
  }

  function resolveCall(entry, node, value) {
    return entry.documents ? resolveImported(entry.document, entry.documents, node, value) : resolve(entry.document, node, value);
  }

  function targetFor(entry, reference = attribute(entry.model, 'calledChoreographyRef')) {
    const node = resolveCall(entry, entry.model, reference);
    return isGlobal(node) || local(node, 'choreography') ? node : null;
  }

  function targetDefinition(entry, target) {
    if (target.ownerDocument === entry.document.xml) return entry.document;
    return [...(entry.documents?.values() ?? [])].find(document => document.xml === target.ownerDocument);
  }

  function globalExchange(entry, global) {
    const document = targetDefinition(entry, global);
    const initiating = member(document, global, 'initiatingParticipantRef');
    const flows = children(global, MODEL, 'messageFlow');
    const first = flows.find(flow => member(document, flow, 'sourceRef') === initiating);
    const second = flows.find(flow => member(document, flow, 'targetRef') === initiating);
    return { document, initiating, first, second, flows };
  }

  function participantLink(entry, association, key) {
    const ref = child(association, MODEL, key);
    return resolveCall(entry, ref ?? association, ref?.textContent ?? attribute(association, key));
  }

  function taskState(entry) {
    const { document, model } = entry;
    const bands = [...(entry.bands ?? [])].sort((a, b) => bounds(a.geometry).y - bounds(b.geometry).y);
    const participants = refs(document, model, 'participantRef');
    const [top, bottom] = bands.length === 2 ? bands.map(band => band.model) : participants;
    const initiating = member(document, model, 'initiatingParticipantRef');
    const flows = refs(document, model, 'messageFlowRef');
    const sent = flow => member(document, flow, 'sourceRef');
    const target = isCall(model) && targetFor(entry);
    const exchange = isGlobal(target) && globalExchange(entry, target);
    const first = exchange ? exchange.first : flows.find(flow => flow && sent(flow) === initiating);
    const second = exchange ? exchange.second : flows.find(flow => flow && sent(flow) !== initiating);
    const linkedMessages = children(entry.collaboration, MODEL, 'messageFlowAssociation')
      .map(link => member(document, link, 'innerMessageFlowRef')).filter(Boolean);
    const visible = participant => ['true', '1'].includes(attribute(bands.find(band => band.model === participant)?.element, 'isMessageVisible'));
    const shown = participant => visible(participant) && !linkedMessages.includes(participant === initiating ? first : second);
    return { bands, participants, top, bottom, initiating, flows, first, second, visible, shown, target, exchange };
  }

  function fields(entry) {
    const { document, model } = entry;
    const current = taskState(entry);
    const participants = membersFor(document, model.parentElement);
    const display = flow => attribute(member(document, flow, 'messageRef'), 'name') || attribute(flow, 'name');
    return { participants, top: current.top, bottom: current.bottom, initiating: current.initiating,
      request: display(current.first), response: display(current.second), responsePresent: Boolean(current.second),
      requestVisible: current.visible(current.initiating),
      responseVisible: current.visible(current.initiating === current.top ? current.bottom : current.top),
      loop: attribute(model, 'loopType') || 'None', newAllowed: !isSub(model.parentElement) };
  }

  function verify(entry, values) {
    const current = taskState(entry);
    const available = new Set(membersFor(entry.document, entry.model.parentElement).map(id));
    for (const [participant, label] of [[values.top, values.topName], [values.bottom, values.bottomName]]) {
      if ((!available.has(participant) && (participant !== '@new' || isSub(entry.model.parentElement))) || !label.trim())
        throw new Error('Choose a participant and enter a name for each band.');
    }
    for (const value of Object.values(values.multiplicity)) verifyMultiplicity(value);
    if (values.top !== '@new' && values.top === values.bottom)
      throw new Error('A choreography task needs two distinct participants.');
    if (!['top', 'bottom'].includes(values.initiating))
      throw new Error('Choose the initiating participant.');
    if (!isScope(entry.model.parentElement) || current.participants.length > 2 || current.bands.length > 2 ||
        current.flows.some(flow => !local(flow, 'messageFlow')) || current.flows.length > 2 ||
        current.flows.length !== Number(Boolean(current.first)) + Number(Boolean(current.second)))
      throw new Error('This task has participant or message links outside the editable profile.');
    const proposed = [values.top === '@new' ? '@new:top' : values.top,
      values.bottom === '@new' ? '@new:bottom' : values.bottom];
    verifyNeighbors(entry.document, entry.model, proposed, proposed[values.initiating === 'top' ? 0 : 1],
      entry.documents, undefined, values.responsePresent);
    return current;
  }

  function verifySequence(document, source, target, documents) {
    if (isActivity(source) && isActivity(target)) {
      const initiator = member(document, target, 'initiatingParticipantRef');
      if (initiator && !refs(document, source, 'participantRef').includes(initiator))
        throw new Error('The next initiator must participate in the preceding choreography activity.');
    }
    verifyRelativeTimers(document, source.parentElement, { connection: [source, target] });
    verifyBoundaryTimers(document, source.parentElement, { connection: [source, target] });
    const edit = { connection: [source, target], documents };
    let scope = source.parentElement;
    while (scope && isScope(scope)) {
      verifyEventGateways(document, scope, edit);
      let parent = scope.parentElement;
      while (parent && !isScope(parent)) parent = parent.parentElement;
      scope = parent;
    }
    verifySynchronizingGateways(document, source.parentElement, edit);
    verifyLinks(document, source.parentElement, { connection: [source, target] });
  }

  function sequenceConnections(document, scope, extra) {
    const connections = children(scope, MODEL, 'sequenceFlow')
      .map(flow => [member(document, flow, 'sourceRef'), member(document, flow, 'targetRef')]);
    if (extra) connections.push(extra);
    return connections;
  }

  function throughGateways(frontier, neighbors) {
    const activities = new Set(), gateways = new Set();
    const remaining = [...frontier];
    while (remaining.length) {
      const node = remaining.pop();
      if (isActivity(node)) activities.add(node);
      if (!isGateway(node) || gateways.has(node)) continue;
      gateways.add(node);
      remaining.push(...(neighbors.get(node) ?? []));
    }
    return { activities, gateways };
  }

  function messageParticipants(document, activity) {
    const participants = new Set();
    const collect = node => {
      for (const childNode of node.children) {
        if (local(childNode, 'messageFlowRef')) {
          const flow = resolve(document, childNode, childNode.textContent);
          if (!local(flow, 'messageFlow')) continue;
          for (const role of ['sourceRef', 'targetRef']) {
            const participant = member(document, flow, role);
            if (local(participant, 'participant')) participants.add(id(participant));
          }
        } else collect(childNode);
      }
    };
    collect(activity);
    return participants;
  }

  function containsCallChoreography(activity) {
    const pending = [activity], visited = new Set();
    while (pending.length) {
      const current = pending.pop();
      if (visited.has(current)) continue;
      visited.add(current);
      if (local(current, 'callChoreography')) return true;
      pending.push(...current.children);
    }
    return false;
  }

  function activityMessageRoles(document, activity, documents, edit) {
    const roles = { senders: new Set(), receivers: new Set(), resolvable: true };
    const activeCalls = new Set();
    const endpoint = (participant, mapping) => {
      if (!local(participant, 'participant')) { roles.resolvable = false; return null; }
      if (!mapping) return id(participant) || null;
      const mapped = mapping.get(id(participant));
      if (!mapped) roles.resolvable = false;
      return mapped || null;
    };
    const addFlow = (ownerDocument, flow, mapping) => {
      if (!local(flow, 'messageFlow')) { roles.resolvable = false; return; }
      const sender = endpoint(member(ownerDocument, flow, 'sourceRef'), mapping);
      const receiver = endpoint(member(ownerDocument, flow, 'targetRef'), mapping);
      if (sender) roles.senders.add(sender);
      if (receiver) roles.receivers.add(receiver);
    };
    let collectNode, collectCall;
    collectCall = (call, ownerDocument, mapping) => {
      if (activeCalls.has(call)) { roles.resolvable = false; return; }
      activeCalls.add(call);
      let target, targetDocument, callMapping = new Map();
      if (edit?.call?.activity === call || edit?.call?.activity?.ownerDocument === call?.ownerDocument &&
          id(edit.call.activity) === id(call)) {
        target = edit.call.target;
        targetDocument = target && targetDefinition({ document: ownerDocument, documents }, target);
        for (const [innerId, callerIndex] of edit.call.mappings) {
          const caller = edit.call.callers[callerIndex];
          const outer = mapping ? mapping.get(caller) : caller;
          if (outer) callMapping.set(innerId, outer);
          else roles.resolvable = false;
        }
      } else {
        const entry = { document: ownerDocument, documents, model: call };
        target = targetFor(entry);
        targetDocument = target && targetDefinition(entry, target);
        if (targetDocument) {
          for (const association of children(call, MODEL, 'participantAssociation')) {
            const inner = participantLink(entry, association, 'innerParticipantRef');
            const outer = participantLink(entry, association, 'outerParticipantRef');
            const mapped = endpoint(outer, mapping);
            if (inner && mapped) callMapping.set(id(inner), mapped);
            else roles.resolvable = false;
          }
        }
      }
      if (!target || !targetDocument || (!isGlobal(target) && !local(target, 'choreography')))
        roles.resolvable = false;
      else if (isGlobal(target)) {
        for (const flow of children(target, MODEL, 'messageFlow')) addFlow(targetDocument, flow, callMapping);
      } else collectNode(targetDocument, target, callMapping);
      activeCalls.delete(call);
    };
    collectNode = (ownerDocument, node, mapping) => {
      if (isCall(node)) { collectCall(node, ownerDocument, mapping); return; }
      if (isGlobal(node)) {
        for (const flow of children(node, MODEL, 'messageFlow')) addFlow(ownerDocument, flow, mapping);
        return;
      }
      for (const item of node.children) {
        if (local(item, 'messageFlowRef')) {
          addFlow(ownerDocument, resolve(ownerDocument, item, item.textContent), mapping);
        } else if (local(item, 'callChoreography')) {
          collectCall(item, ownerDocument, mapping);
        } else collectNode(ownerDocument, item, mapping);
      }
    };

    if (activity === edit?.activity && isTask(activity)) {
      const sender = edit.initiator;
      const participants = edit.participants ?? refs(document, activity, 'participantRef').map(id);
      if (!sender || !participants.includes(sender)) roles.resolvable = false;
      else {
        roles.senders.add(sender);
        for (const participant of participants) if (participant !== sender) roles.receivers.add(participant);
        if (edit.responsePresent ?? refs(document, activity, 'messageFlowRef').length > 1) {
          for (const participant of participants) if (participant !== sender) roles.senders.add(participant);
          roles.receivers.add(sender);
        }
      }
    } else collectNode(document, activity, null);
    return roles;
  }

  function verifySynchronizingGateways(document, scope, edit) {
    if (!child(scope, MODEL, 'parallelGateway') && !child(scope, MODEL, 'inclusiveGateway')) return;
    const predecessors = new Map(), successors = new Map();
    for (const [source, target] of sequenceConnections(document, scope, edit.connection)) {
      if (source?.parentElement !== scope || target?.parentElement !== scope) continue;
      if (!predecessors.has(target)) predecessors.set(target, []);
      if (!successors.has(source)) successors.set(source, []);
      predecessors.get(target).push(source);
      successors.get(source).push(target);
    }
    const branchActivitiesToReconvergence = gateway => {
      const firstNodes = successors.get(gateway) ?? [];
      const starts = new Set(firstNodes);
      const branches = firstNodes.map(first => {
        const distance = new Map([[first, 0]]), pending = [first];
        while (pending.length) {
          const current = pending.pop();
          if (!current || current === gateway) continue;
          for (const next of successors.get(current) ?? []) {
            if (!next || next === gateway || starts.has(next) && next !== first || distance.has(next)) continue;
            distance.set(next, distance.get(current) + 1);
            pending.push(next);
          }
        }
        return distance;
      });
      const mergePoints = new Set();
      for (let left = 0; left < branches.length; left++) for (let right = left + 1; right < branches.length; right++) {
        let bestDistance = Infinity, bestIsGateway = false;
        const pairMerges = new Set();
        const candidates = [];
        for (const [node, leftDistance] of branches[left]) {
          const rightDistance = branches[right].get(node);
          if (rightDistance === undefined || starts.has(node) || (predecessors.get(node) ?? []).length < 2) continue;
          candidates.push({ node, score: Math.max(leftDistance, rightDistance), gateway: isGateway(node) });
        }
        for (const { node, score, gateway: gatewayNode } of candidates) {
          const followsMerge = candidates.some(prior => {
            if (prior.node === node || !prior.gateway) return false;
            const pending = [...(successors.get(prior.node) ?? [])], visited = new Set();
            while (pending.length) {
              const next = pending.pop();
              if (!next || next === gateway || visited.has(next)) continue;
              if (next === node) return true;
              visited.add(next);
              pending.push(...(successors.get(next) ?? []));
            }
            return false;
          });
          if (followsMerge) continue;
          if (score < bestDistance || score === bestDistance && gatewayNode && !bestIsGateway) {
            bestDistance = score;
            bestIsGateway = gatewayNode;
            pairMerges.clear();
          }
          if (score === bestDistance && gatewayNode === bestIsGateway) pairMerges.add(node);
        }
        for (const node of pairMerges) mergePoints.add(node);
      }
      const activities = new Set();
      for (const first of firstNodes) {
        const visited = new Set(), pending = [first];
        while (pending.length) {
          const current = pending.pop();
          if (!current || current === gateway || mergePoints.has(current) || starts.has(current) && current !== first || visited.has(current)) continue;
          visited.add(current);
          if (isActivity(current)) activities.add(current);
          pending.push(...(successors.get(current) ?? []));
        }
      }
      return activities;
    };
    const before = edit.connection ? [edit.connection[0]] : predecessors.get(edit.activity) ?? [];
    const after = edit.connection ? [edit.connection[1]] : successors.get(edit.activity) ?? [];
    const affected = edit.allInclusive
      ? new Set(children(scope, MODEL, 'inclusiveGateway'))
      : new Set([...throughGateways(before, predecessors).gateways, ...throughGateways(after, successors).gateways]);
    for (const gateway of affected) {
      const inclusive = local(gateway, 'inclusiveGateway');
      if (!inclusive && !local(gateway, 'parallelGateway')) continue;
      const incoming = throughGateways([gateway], predecessors).activities;
      const outgoing = throughGateways([gateway], successors).activities;
      const initiators = new Set([...outgoing].map(activity => activity === edit.activity ? edit.initiator :
        id(member(document, activity, 'initiatingParticipantRef'))).filter(Boolean));
      const inclusiveSplit = inclusive && (successors.get(gateway)?.length ?? 0) > 1;
      if (inclusiveSplit && initiators.size > 1)
        throw new Error('Branches of a choreography inclusive split must have the same initiating participant.');
      if (inclusiveSplit && incoming.size) {
        let commonSenders = null, commonReceivers = null;
        for (const activity of incoming) {
          const roles = activityMessageRoles(document, activity, edit.documents, edit);
          if (!roles.resolvable || !roles.senders.size || !roles.receivers.size)
            throw new Error('The activities preceding an inclusive split must have resolvable message senders and receivers.');
          commonSenders = commonSenders === null ? roles.senders : new Set([...commonSenders].filter(party => roles.senders.has(party)));
          commonReceivers = commonReceivers === null ? roles.receivers : new Set([...commonReceivers].filter(party => roles.receivers.has(party)));
        }
        const commonRoles = new Set([...(commonSenders ?? []), ...(commonReceivers ?? [])]);
        if (!commonRoles.size || [...initiators].some(initiator => !commonRoles.has(initiator)))
          throw new Error('Every initiator after an inclusive split must be the common sender or receiver of the preceding activities.');
        let sendersResolvable = true;
        for (const activity of branchActivitiesToReconvergence(gateway)) {
          const roles = activityMessageRoles(document, activity, edit.documents, edit);
          if (!roles.resolvable || !roles.senders.size) { sendersResolvable = false; break; }
          for (const preceding of incoming) {
            const participants = preceding === edit.activity ? edit.participants : refs(document, preceding, 'participantRef').map(id);
            if ([...roles.senders].some(sender => !participants.includes(sender)))
              throw new Error('Every sender after an inclusive split must participate in each preceding choreography activity.');
          }
        }
        if (!sendersResolvable)
          throw new Error('The senders after an inclusive split must resolve to participants of every preceding choreography activity.');
      }
      for (const activity of incoming) {
        const participants = activity === edit.activity ? edit.participants : refs(document, activity, 'participantRef').map(id);
        for (const initiator of initiators) {
          if (participants.includes(initiator)) continue;
          throw new Error(inclusive ? 'Each initiator after an inclusive gateway must participate in every preceding choreography activity.' :
            'Each initiator after a parallel gateway must participate in every preceding choreography activity.');
        }
      }
    }
  }

  function verifyChoreographyDataVisibility(document, documents = new Map([[document.path, document]])) {
    const scopes = [...document.index.values()].filter(scope =>
      local(scope, 'choreography') || local(scope, 'subChoreography'));
    const graphs = new Map();
    for (const scope of scopes) {
      verifySynchronizingGateways(document, scope, { documents, allInclusive: true });
      const predecessors = new Map(), successors = new Map();
      for (const [source, target] of sequenceConnections(document, scope)) {
        if (source?.parentElement !== scope || target?.parentElement !== scope) continue;
        if (!predecessors.has(target)) predecessors.set(target, []);
        if (!successors.has(source)) successors.set(source, []);
        predecessors.get(target).push(source);
        successors.get(source).push(target);
      }
      const linkedEvents = new Set();
      for (const group of scopedLinks(scope).values()) {
        if (group.catches.length !== 1) continue;
        const catcher = group.catches[0].event;
        linkedEvents.add(catcher);
        for (const thrower of group.throws) {
          linkedEvents.add(thrower.event);
          if (!successors.has(thrower.event)) successors.set(thrower.event, []);
          if (!predecessors.has(catcher)) predecessors.set(catcher, []);
          successors.get(thrower.event).push(catcher);
          predecessors.get(catcher).push(thrower.event);
        }
      }
      graphs.set(scope, { predecessors, successors, linkedEvents });
    }
    const contexts = new Map();
    function reachable(start, connections, blocked = null) {
      const visited = new Set(), pending = [start];
      while (pending.length) {
        const current = pending.pop();
        if (!current || current === blocked || visited.has(current)) continue;
        visited.add(current);
        pending.push(...(connections.get(current) ?? []));
      }
      return visited;
    }
    function upstreamVisibility(start, graph) {
      const visible = new Set();
      const nodes = new Set([...graph.predecessors.keys(), ...graph.successors.keys()]);
      for (const neighbors of graph.predecessors.values()) for (const node of neighbors) nodes.add(node);
      for (const neighbors of graph.successors.values()) for (const node of neighbors) nodes.add(node);
      const before = new Set();
      for (const node of nodes) {
        if (node === start || (graph.predecessors.get(node)?.length ?? 0) > 0) continue;
        for (const prior of reachable(node, graph.successors, start)) before.add(prior);
      }
      const visited = new Set(), pending = [start];
      let unresolvedCall = false;
      while (pending.length) {
        const current = pending.pop();
        if (!current || visited.has(current)) continue;
        visited.add(current);
        for (const source of graph.predecessors.get(current) ?? []) {
          if (!source || source === start || !before.has(source)) continue;
          if (isActivity(source)) {
            const roles = activityMessageRoles(document, source, documents);
            if (!roles.resolvable) unresolvedCall = true;
            for (const participant of [...roles.senders, ...roles.receivers]) visible.add(participant);
          }
          pending.push(source);
        }
      }
      return { visible, unresolvedCall };
    }
    function branchActivities(gateway, graph) {
      const branches = (graph.successors.get(gateway) ?? []).map(target => reachable(target, graph.successors, gateway));
      const arrivals = new Map();
      for (const branch of branches)
        for (const node of branch) arrivals.set(node, (arrivals.get(node) ?? 0) + 1);
      const activities = new Set();
      for (const branch of branches)
        for (const node of branch)
          if (arrivals.get(node) === 1 && isActivity(node)) activities.add(node);
      return activities;
    }

    function isEventGatewayAlternative(event, graph) {
      const visited = new Set(), pending = [...(graph.predecessors.get(event) ?? [])];
      while (pending.length) {
        const node = pending.pop();
        if (!node || visited.has(node)) continue;
        visited.add(node);
        if (local(node, 'eventBasedGateway')) return true;
        if (!isGateway(node)) continue;
        pending.push(...(graph.predecessors.get(node) ?? []));
      }
      return false;
    }

    for (const scope of scopes) {
      const graph = graphs.get(scope);
      const inherited = contexts.get(scope) ?? { visible: new Set(), unresolvedCall: false };
      for (const nested of children(scope, MODEL, 'subChoreography')) {
        const prior = upstreamVisibility(nested, graph);
        contexts.set(nested, {
          visible: new Set([...inherited.visible, ...prior.visible]),
          unresolvedCall: inherited.unresolvedCall || prior.unresolvedCall
        });
      }
      for (const gateway of children(scope, MODEL, 'inclusiveGateway')) {
        const defaultFlow = member(document, gateway, 'default');
        const conditional = children(scope, MODEL, 'sequenceFlow').some(flow =>
          member(document, flow, 'sourceRef') === gateway && flow !== defaultFlow &&
          children(flow, MODEL, 'conditionExpression').length);
        if (!conditional) continue;
        const outgoing = branchActivities(gateway, graph);
        let unresolvedCall = inherited.unresolvedCall;
        for (const activity of outgoing)
          if (containsCallChoreography(activity) && !activityMessageRoles(document, activity, documents).resolvable)
            unresolvedCall = true;
        const prior = upstreamVisibility(gateway, graph);
        unresolvedCall ||= prior.unresolvedCall;
        const visible = new Set([...inherited.visible, ...prior.visible]);
        const affected = new Set();
        for (const activity of outgoing)
          for (const participant of refs(document, activity, 'participantRef').map(id)) affected.add(participant);
        if (unresolvedCall)
          throw new Error('Cannot prove inclusive gateway data visibility because a called choreography target or participant mapping is unresolved.');
        if (affected.size && [...affected].some(participant => !visible.has(participant)))
          throw new Error('Every participant affected by a conditional inclusive gateway must send or receive an upstream choreography message.');
      }
      const participants = isSub(scope) ? refs(document, scope, 'participantRef').map(id) :
        children(scope, MODEL, 'participant').map(id);
      for (const event of children(scope, MODEL, 'intermediateCatchEvent')) {
        const conditional = children(event, MODEL, 'conditionalEventDefinition').length ||
          children(event, MODEL, 'eventDefinitionRef').some(ref =>
            local(resolveImported(document, documents, ref, ref.textContent), 'conditionalEventDefinition'));
        if (!conditional || !(graph.predecessors.get(event)?.length) || isEventGatewayAlternative(event, graph)) continue;
        const prior = upstreamVisibility(event, graph);
        const visible = new Set([...inherited.visible, ...prior.visible]);
        if (!participants.length || prior.unresolvedCall || inherited.unresolvedCall) continue;
        if (participants.some(participant => !visible.has(participant)))
          throw new Error('Every participant in a normal-flow conditional choreography event must receive an upstream choreography message.');
      }
    }
  }

  function linkDefinition(node) {
    return child(node, MODEL, 'linkEventDefinition');
  }

  function scopedLinks(scope, edit) {
    const groups = new Map();
    for (const event of scope.children) {
      if (!local(event, 'intermediateCatchEvent') && !local(event, 'intermediateThrowEvent')) continue;
      const definition = linkDefinition(event);
      if (!definition) continue;
      const name = event === edit?.link ? edit.name : attribute(definition, 'name');
      if (!name) continue;
      if (!groups.has(name)) groups.set(name, { catches: [], throws: [] });
      const group = groups.get(name);
      (local(event, 'intermediateCatchEvent') ? group.catches : group.throws).push({ event, definition });
    }
    return groups;
  }

  function addLink(document, event, makeId) {
    const scope = event.parentElement;
    const definition = linkDefinition(event);
    definition.setAttribute('id', makeId(document, 'linkEventDefinition'));
    let name = attribute(definition, 'name');
    if (local(event, 'intermediateCatchEvent')) {
      const groups = scopedLinks(scope);
      if (groups.get(name)?.catches.length > 1) {
        for (let suffix = 2; ; suffix += 1) {
          const candidate = `${name} ${suffix}`;
          if (groups.get(candidate)?.catches.length) continue;
          name = candidate;
          break;
        }
        definition.setAttribute('name', name);
      }
    }
    syncLinks(document, scope, [name], makeId);
  }

  function syncLinks(document, scope, names, makeId) {
    const groups = scopedLinks(scope);
    for (const name of new Set(names)) {
      const group = groups.get(name);
      if (!group || group.catches.length > 1) continue;
      for (const member of [...group.catches, ...group.throws])
        if (!id(member.definition)) member.definition.setAttribute('id', makeId(document, 'linkEventDefinition'));
      reindex(document);
      const catcher = group.catches[0]?.definition;
      if (catcher) setRefs(document, catcher, 'source', group.throws.map(item => item.definition));
      for (const { definition } of group.throws) setRefs(document, definition, 'target', catcher ? [catcher] : []);
    }
  }

  function verifyLinks(document, scope, edit) {
    const [source, target] = edit.connection ?? [];
    if (linkDefinition(source) && local(source, 'intermediateThrowEvent') ||
        linkDefinition(target) && local(target, 'intermediateCatchEvent'))
      throw new Error('Sequence flows enter a throw link and leave its catch link.');
    const connections = sequenceConnections(document, scope, edit.connection);
    for (const [name, group] of scopedLinks(scope, edit)) {
      if (edit.link && edit.name === name && group.catches.length > 1)
        throw new Error('Use one catch link with this name at this choreography level.');
      const catcher = group.catches[0]?.event;
      if (!catcher || group.catches.length !== 1) continue;
      const sources = new Set(group.throws.map(item => item.event));
      const before = connections.filter(([from, to]) => isActivity(from) && sources.has(to));
      const after = connections.filter(([from, to]) => from === catcher && isActivity(to));
      for (const incoming of before) for (const outgoing of after) {
        const predecessor = incoming[0], successor = outgoing[1];
        if (incoming !== edit.connection && outgoing !== edit.connection && predecessor !== edit.activity &&
            successor !== edit.activity && !sources.has(edit.link) && catcher !== edit.link) continue;
        const participants = predecessor === edit.activity ? edit.participants : refs(document, predecessor, 'participantRef').map(id);
        const initiator = successor === edit.activity ? edit.initiator : id(member(document, successor, 'initiatingParticipantRef'));
        if (initiator && !participants.includes(initiator))
          throw new Error('The next initiator must participate in the choreography activity before the throw link.');
      }
    }
  }

  function verifyLinkEdit(entry, properties, value) {
    if (isScope(entry.model.parentElement) && properties.trigger === 'link')
      verifyLinks(entry.document, entry.model.parentElement, { link: entry.model, name: value.linkName.trim() });
  }

  function firstEventGatewayNodes(roots, neighbors) {
    const activities = new Set(), catches = new Set(), gateways = new Set(), invalid = new Set();
    const pending = [...roots];
    while (pending.length) {
      const node = pending.pop();
      if (!node) continue;
      if (isActivity(node)) { activities.add(node); continue; }
      if (local(node, 'intermediateCatchEvent')) { catches.add(node); continue; }
      if (isGateway(node)) {
        if (gateways.has(node)) continue;
        gateways.add(node);
        pending.push(...(neighbors.get(node) ?? []));
        continue;
      }
      invalid.add(node);
    }
    return { activities: [...activities], catches: [...catches], gateways: [...gateways], invalid: [...invalid] };
  }

  function firstActivitiesInScope(document, scope, edit) {
    const extra = edit?.connection?.[0]?.parentElement === scope ? edit.connection : undefined;
    const connections = sequenceConnections(document, scope, extra);
    const successors = new Map();
    const incoming = new Set();
    for (const [source, target] of connections) {
      if (!source || !target) continue;
      incoming.add(target);
      if (!successors.has(source)) successors.set(source, []);
      successors.get(source).push(target);
    }
    const starts = children(scope, MODEL, 'startEvent');
    const first = starts.length
      ? connections.filter(([source]) => starts.includes(source)).map(([, target]) => target)
      : [...scope.children].filter(node => (isActivity(node) || isGateway(node)) && !incoming.has(node));
    return [...throughGateways(first, successors).activities];
  }

  function exchangeRoles(document, activity, documents, edit, visiting = new Set()) {
    if (!activity || visiting.has(activity)) return [];
    const nextVisiting = new Set(visiting);
    nextVisiting.add(activity);
    if (isTask(activity) && activity === edit?.activity) {
      const sender = edit.initiator;
      return sender ? edit.participants.filter(party => party !== sender)
        .map(receiver => ({ sender, receiver })) : [];
    }
    if (isTask(activity) || isGlobal(activity)) {
      const sender = member(document, activity, 'initiatingParticipantRef');
      const flows = isGlobal(activity) ? children(activity, MODEL, 'messageFlow') : refs(document, activity, 'messageFlowRef');
      const first = flows.find(flow => member(document, flow, 'sourceRef') === sender);
      const receiver = first && member(document, first, 'targetRef');
      return sender && receiver ? [{ sender: id(sender), receiver: id(receiver) }] : [];
    }
    if (isSub(activity)) {
      const rows = firstActivitiesInScope(document, activity, edit).map(first =>
        exchangeRoles(document, first, documents, edit, nextVisiting));
      return rows.length && rows.every(row => row.length) ? rows.flat() : [];
    }
    if (!isCall(activity)) return [];
    const callEntry = { document, documents, model: activity };
    let target;
    try {
      target = edit?.call?.activity === activity ? edit.call.target :
        targetFor(callEntry, attribute(activity, 'calledChoreographyRef'));
    } catch (error) {
      return [];
    }
    if (!target || (!isGlobal(target) && !local(target, 'choreography'))) return [];
    const targetDocument = targetDefinition(callEntry, target);
    if (!targetDocument) return [];
    const innerRows = isGlobal(target)
      ? [exchangeRoles(targetDocument, target, documents, null, nextVisiting)]
      : firstActivitiesInScope(targetDocument, target, edit).map(first =>
        exchangeRoles(targetDocument, first, documents, null, nextVisiting));
    if (!innerRows.length || innerRows.some(row => !row.length)) return [];
    const innerRoles = innerRows.flat();
    const mapped = participant => {
      if (edit?.call?.activity === activity) {
        const mapping = edit.call.mappings.find(([inner]) => inner === participant);
        return mapping ? edit.call.callers[mapping[1]] ?? null : null;
      }
      const inner = targetDocument.index.get(participant);
      const association = children(activity, MODEL, 'participantAssociation').find(pair => {
        try {
          return participantLink(callEntry, pair, 'innerParticipantRef') === inner;
        } catch (error) {
          return false;
        }
      });
      if (!association) return null;
      try {
        return id(participantLink(callEntry, association, 'outerParticipantRef')) || null;
      } catch (error) {
        return null;
      }
    };
    const mappedRoles = innerRoles.map(role => ({ sender: mapped(role.sender), receiver: mapped(role.receiver) }));
    return mappedRoles.some(role => !role.sender || !role.receiver) ? [] : mappedRoles;
  }

  function verifyEventGateways(document, scope, edit) {
    const connections = sequenceConnections(document, scope, edit.connection);
    const predecessors = new Map(), successors = new Map();
    for (const [source, target] of connections) {
      if (source?.parentElement !== scope || target?.parentElement !== scope) continue;
      if (!predecessors.has(target)) predecessors.set(target, []);
      if (!successors.has(source)) successors.set(source, []);
      predecessors.get(target).push(source);
      successors.get(source).push(target);
    }
    const parties = activity => activity === edit.activity ? edit.participants : refs(document, activity, 'participantRef').map(id);
    const initiator = activity => activity === edit.activity ? edit.initiator : id(member(document, activity, 'initiatingParticipantRef'));
    const catchTrigger = node => local(node, 'intermediateCatchEvent') ? BpmnEditorEvents.descriptor(document, node)?.trigger : '';
    const affected = new Set(edit.connection ?? []);
    if (edit.activity) {
      affected.add(edit.activity);
      for (const [source, target] of connections) {
        if (source === edit.activity) affected.add(target);
        if (target === edit.activity) affected.add(source);
      }
    }
    for (const node of [...affected]) {
      let parent = node?.parentElement;
      while (parent && parent !== scope) {
        if (isSub(parent)) affected.add(parent);
        parent = parent.parentElement;
      }
    }
    const affectedIds = new Set([...affected].map(id).filter(Boolean));
    const touches = node => affected.has(node) || affectedIds.has(id(node));
    const gateways = new Set(children(scope, MODEL, 'eventBasedGateway').filter(touches));
    for (const gateway of children(scope, MODEL, 'eventBasedGateway')) {
      const right = firstEventGatewayNodes(successors.get(gateway) ?? [], successors);
      const left = firstEventGatewayNodes(predecessors.get(gateway) ?? [], predecessors);
      const nearby = [...right.activities, ...right.catches, ...right.gateways,
        ...left.activities, ...left.catches, ...left.gateways];
      if (nearby.some(touches)) gateways.add(gateway);
    }
    for (const gateway of gateways) {
      const right = firstEventGatewayNodes(successors.get(gateway) ?? [], successors);
      const left = firstEventGatewayNodes(predecessors.get(gateway) ?? [], predecessors);
      if (right.invalid.length || right.catches.some(event => !['timer', 'signal'].includes(catchTrigger(event))))
        throw new Error('A choreography event gateway branch must lead through gateway-only paths to an activity, another gateway, a timer catch or a signal catch.');
      for (const target of successors.get(gateway) ?? []) {
        if ((predecessors.get(target) ?? []).length !== 1)
          throw new Error('A choreography event-gateway configuration target must have only one incoming sequence flow.');
      }
      const roleRows = right.activities.map(activity => {
        if (!isSub(activity) && !isCall(activity)) {
          const participants = activity === edit.activity ? edit.participants :
            refs(document, activity, 'participantRef').map(id);
          const sender = activity === edit.activity ? edit.initiator :
            id(member(document, activity, 'initiatingParticipantRef'));
          return { senders: sender ? new Set([sender]) : new Set(),
            receivers: new Set(participants.filter(party => party !== sender)) };
        }
        const exchanges = exchangeRoles(document, activity, edit.documents, edit);
        return { senders: new Set(exchanges.map(exchange => exchange.sender)),
          receivers: new Set(exchanges.map(exchange => exchange.receiver)), resolvable: exchanges.length > 0 };
      });
      const senders = new Set(roleRows.flatMap(row => [...row.senders]));
      const receiverSets = roleRows.map(row => row.receivers).filter(receivers => receivers.size);
      const commonReceiver = receiverSets.length > 0 &&
        [...receiverSets[0]].some(receiver => receiverSets.every(candidates => candidates.has(receiver)));
      if (roleRows.some(row => row.resolvable === false))
        throw new Error('The first choreography exchange on each event-gateway activity branch must be resolvable.');
      if (senders.size > 1 && !commonReceiver)
        throw new Error('The task branches of a choreography event gateway must share a sender or a receiver.');
      if (!right.catches.some(event => catchTrigger(event) === 'timer')) continue;
      const required = new Set(right.activities.flatMap(parties));
      const preceding = left.activities.map(parties);
      if (preceding.some(participants => [...required].some(party => !participants.includes(party))))
        throw new Error('When a choreography event gateway has a timer, its branch participants must take part in the preceding activity.');
    }
  }

  function verifyRelativeTimers(document, scope, edit) {
    const connections = sequenceConnections(document, scope, edit.connection);
    const outgoingBySource = new Map();
    for (const outgoing of connections) {
      const source = outgoing[0];
      if (!outgoingBySource.has(source)) outgoingBySource.set(source, []);
      outgoingBySource.get(source).push(outgoing);
    }
    for (const incoming of connections) {
      const [before, timer] = incoming;
      if (!isActivity(before) || !local(timer, 'intermediateCatchEvent')) continue;
      const definition = BpmnEditorEvents.descriptor(document, timer)?.definition;
      if (!local(definition, 'timerEventDefinition')) continue;
      const relative = timer === edit.timer ? ['timeDuration', 'timeCycle'].includes(edit.timerKind)
        : child(definition, MODEL, 'timeDuration') || child(definition, MODEL, 'timeCycle');
      if (!relative) continue;
      for (const outgoing of outgoingBySource.get(timer) ?? []) {
        const after = outgoing[1];
        if (!isActivity(after)) continue;
        if (incoming !== edit.connection && outgoing !== edit.connection && timer !== edit.timer &&
            before !== edit.activity && after !== edit.activity) continue;
        const available = before === edit.activity ? edit.participants : refs(document, before, 'participantRef').map(id);
        const initiator = after === edit.activity ? edit.initiator : id(member(document, after, 'initiatingParticipantRef'));
        if (initiator && !available.includes(initiator))
          throw new Error('The next initiator must participate in the choreography activity before a relative timer.');
      }
    }
  }

  function verifyTimerEdit(entry, properties, value) {
    if (local(entry.model, 'intermediateCatchEvent') && isScope(entry.model.parentElement) && properties.trigger === 'timer')
      verifyRelativeTimers(entry.document, entry.model.parentElement, { timer: entry.model, timerKind: value.expressionType });
  }

  function verifyBoundaryTimers(document, scope, edit) {
    const hosts = new Set(children(scope, MODEL, 'boundaryEvent').filter(event =>
      BpmnEditorEvents.descriptor(document, event)?.trigger === 'timer').map(event => member(document, event, 'attachedToRef')));
    if (edit.boundaryHost) hosts.add(edit.boundaryHost);
    if (!hosts.size) return;
    const participants = activity => activity === edit.activity ? edit.participants : refs(document, activity, 'participantRef').map(id);
    const connections = sequenceConnections(document, scope, edit.connection);
    const incoming = new Map();
    for (const connection of connections) {
      const [source, target] = connection;
      if (!incoming.has(target)) incoming.set(target, []);
      incoming.get(target).push(connection);
    }
    const sameConnection = (left, right) => left && right && left[0] === right[0] && left[1] === right[1];
    for (const host of hosts) {
      const pending = [host], visited = new Set(), predecessors = new Set();
      let touchedPath = false;
      while (pending.length) {
        const current = pending.pop();
        if (visited.has(current)) continue;
        visited.add(current);
        for (const connection of incoming.get(current) ?? []) {
          const [source] = connection;
          if (sameConnection(connection, edit.connection)) touchedPath = true;
          if (isActivity(source)) predecessors.add(source);
          else if (isGateway(source)) pending.push(source);
        }
      }
      if (!edit.connection) touchedPath = edit.boundaryHost === host || edit.activity === host || predecessors.has(edit.activity);
      if (!touchedPath) continue;
      for (const source of predecessors) {
        if (participants(host).some(party => !participants(source).includes(party)))
          throw new Error('All participants of an activity with a boundary timer must participate in the preceding choreography activity.');
      }
    }
  }

  function verifyBoundaryTimer(document, host) {
    verifyBoundaryTimers(document, host.parentElement, { boundaryHost: host });
  }

  function verifyNeighbors(document, activity, participants, initiator, documents, call, responsePresent) {
    const knownFlows = children(activity.parentElement, MODEL, 'sequenceFlow');
    for (const flow of knownFlows) {
      const source = member(document, flow, 'sourceRef'), target = member(document, flow, 'targetRef');
      if (target === activity && isActivity(source) && source !== activity &&
          !refs(document, source, 'participantRef').some(participant => id(participant) === initiator))
        throw new Error('The initiator must participate in the preceding choreography activity.');
      if (source !== activity || !isActivity(target) || target === activity) continue;
      const next = member(document, target, 'initiatingParticipantRef');
      if (next && !participants.includes(id(next)))
        throw new Error('Keep the next initiator among the participants of this choreography activity.');
    }
    verifyRelativeTimers(document, activity.parentElement, { activity, participants, initiator });
    verifyBoundaryTimers(document, activity.parentElement, { activity, participants });
    const edit = { activity, participants, initiator, documents, call, responsePresent };
    let scope = activity.parentElement;
    while (scope && isScope(scope)) {
      verifyEventGateways(document, scope, edit);
      let parent = scope.parentElement;
      while (parent && !isScope(parent)) parent = parent.parentElement;
      scope = parent;
    }
    verifySynchronizingGateways(document, activity.parentElement, edit);
    verifyLinks(document, activity.parentElement, { activity, participants, initiator });
  }

  function setReference(document, node, key, target) {
    if (member(document, node, key) !== target) node.setAttribute(key, id(target));
  }

  function setRefs(document, owner, kind, targets, before) {
    const existing = children(owner, MODEL, kind);
    targets.forEach((target, index) => {
      const ref = existing[index] ?? owner.insertBefore(create(owner, MODEL, 'bpmn', kind), before ?? null);
      if (resolve(document, ref, ref.textContent) !== target) ref.textContent = id(target);
    });
    existing.slice(targets.length).forEach(ref => ref.remove());
  }

  function writeMessage(document, scope, task, flow, from, to, label, addModel) {
    const message = member(document, flow, 'messageRef');
    const endpointChanged = member(document, flow, 'sourceRef') !== from || member(document, flow, 'targetRef') !== to;
    const labelChanged = attribute(message, 'name') !== label;
    if (flow && (endpointChanged || labelChanged) && [...document.index.values()].some(other =>
      other !== task && other && refs(document, other, 'messageFlowRef').includes(flow))) flow = null;
    const result = flow ?? addModel(document, scope, 'messageFlow', {});
    setReference(document, result, 'sourceRef', from);
    setReference(document, result, 'targetRef', to);
    if (labelChanged || !flow) {
      const shared = [...document.index.values()].some(other => other !== result && local(other, 'messageFlow') &&
        member(document, other, 'messageRef') === message);
      const target = message && !shared ? message : addModel(document, document.xml.documentElement, 'message', {});
      target.setAttribute('name', label);
      setReference(document, result, 'messageRef', target);
    }
    return result;
  }

  function writeBands(entry, participants, initiating, values, callbacks) {
    const { document, element } = entry;
    const box = bounds(entry.geometry);
    const current = taskState(entry).bands;
    const plane = element.parentElement;
    const altitude = Math.min(24, box.height / (participants.length + 1));
    const bands = participants.map((participant, index) => {
      const position = index === 0 ? 'top' : index === participants.length - 1 ? 'bottom' : 'middle';
      const previous = current[index];
      const band = previous?.element ?? callbacks.addDi(document, plane, participant, 'BPMNShape');
      setReference(document, band, 'bpmnElement', participant);
      const first = participant === initiating;
      band.setAttribute('participantBandKind', `${position}_${first ? 'initiating' : 'non_initiating'}`);
      band.setAttribute('choreographyActivityShape', attribute(band, 'choreographyActivityShape') || id(element));
      if (values) band.setAttribute('isMessageVisible', String(first ? values.requestVisible : values.responsePresent && values.responseVisible));
      else if (!previous) band.setAttribute('isMessageVisible', 'false');
      if (!previous || current.length !== participants.length) {
        const geometry = previous?.geometry ?? band.appendChild(create(band, DC, 'dc', 'Bounds'));
      const y = index < Math.ceil(participants.length / 2) ? box.y + altitude * index
        : box.y + box.height - altitude * (participants.length - index);
        const before = bounds(previous?.geometry);
        const label = bounds(previous?.labelBounds);
        if (before && label) setNumbers(previous.labelBounds, { x: label.x + box.x - before.x, y: label.y + y - before.y });
        setNumbers(geometry, { x: box.x, y, width: box.width, height: altitude });
      }
      return band;
    });
    for (const extra of current.slice(participants.length)) extra.element.remove();
    return bands;
  }

  function apply(entry, values, callbacks, current) {
    const { document, model } = entry;
    const owner = model.parentElement;
    let scope = owner;
    while (isSub(scope)) scope = scope.parentElement;
    const find = (ref, label, cardinality) => {
      const participant = ref === '@new' ? callbacks.addModel(document, scope, 'participant', {}) : document.index.get(ref);
      if (attribute(participant, 'name') !== label.trim()) participant.setAttribute('name', label.trim());
      writeMultiplicity(participant, cardinality);
      return participant;
    };
    const top = find(values.top, values.topName, values.multiplicity?.top);
    const bottom = find(values.bottom, values.bottomName, values.multiplicity?.bottom);
    const [initiating, receiver] = values.initiating === 'top' ? [top, bottom] : [bottom, top];
    const first = writeMessage(document, scope, model, current.first, initiating, receiver, values.request.trim(), callbacks.addModel);
    const second = values.responsePresent && writeMessage(document, scope, model, current.second, receiver, initiating,
      values.response.trim(), callbacks.addModel);
    setReference(document, model, 'initiatingParticipantRef', initiating);
    setRefs(document, model, 'participantRef', [top, bottom], child(model, MODEL, 'messageFlowRef'));
    setRefs(document, model, 'messageFlowRef', second ? [first, second] : [first]);
    if (values.loop !== (attribute(model, 'loopType') || 'None')) model.setAttribute('loopType', values.loop);
    writeBands(entry, [top, bottom], initiating, values, callbacks);
    document.changed = true;
    reindex(document);
  }

  function initialize(entry, callbacks) {
    const participants = membersFor(entry.document, entry.model.parentElement);
    if (isSub(entry.model) || isCall(entry.model)) {
      const chosen = participants.slice(0, 2);
      applySub(entry, { members: [0, 1].map(index => ({
        id: chosen[index] ? id(chosen[index]) : '@new', name: name(chosen[index]) || `Participant ${index + 1}`
      })), initiator: 0, loop: 'None' }, callbacks);
      return;
    }
    apply(entry, { top: participants[0] ? id(participants[0]) : '@new', topName: name(participants[0]) || 'Participant 1',
      bottom: participants[1] ? id(participants[1]) : '@new', bottomName: name(participants[1]) || 'Participant 2',
      initiating: 'top', request: 'Request', response: '', responsePresent: false,
      requestVisible: true, responseVisible: false, loop: 'None' },
    callbacks, taskState(entry));
  }

  function subFields(entry) {
    const { document, model } = entry;
    const state = taskState(entry);
    const ordered = state.bands.length === state.participants.length ? state.bands.map(band => band.model) : state.participants;
    return { available: membersFor(document, model.parentElement), newAllowed: !isSub(model.parentElement),
      members: ordered.map(participant => ({ id: id(participant), name: name(participant), multiplicity: multiplicity(participant) })),
      initiator: ordered.indexOf(state.initiating), loop: attribute(model, 'loopType') || 'None' };
  }

  function verifySub(entry, values) {
    const { members, initiator } = values;
    const ids = members.map(({ id }) => id);
    const names = new Set(ids.filter(id => id !== '@new'));
    const config = subFields(entry);
    const available = new Set(config.available.map(id));
    if (members.length < 2 || !members[initiator] || names.size !== ids.filter(id => id !== '@new').length ||
        members.some(member => !member.name.trim() || (!available.has(member.id) && (member.id !== '@new' || !config.newAllowed))))
      throw new Error('Choose at least two distinct named participants and one initiator.');
    for (const member of members) verifyMultiplicity(member.multiplicity);
    for (const child of entry.model.children) {
      if (isActivity(child) && refs(entry.document, child, 'participantRef').some(participant => !names.has(id(participant))))
        throw new Error('Retain the participants used by activities inside this sub-choreography.');
    }
    const bands = taskState(entry).bands;
    const removed = new Set(bands.slice(members.length).map(band => id(band.element)));
    if (removed.size && Array.from(entry.element.parentElement.children).some(edge => edge.localName === 'BPMNEdge' &&
        ['sourceElement', 'targetElement'].some(key => removed.has(attribute(edge, key).split(':').at(-1)))))
      throw new Error('An existing diagram connector is still attached to a band being removed.');
    const proposed = ids.map((participant, index) => participant === '@new' ? `@new:${index}` : participant);
    verifyNeighbors(entry.document, entry.model, proposed, proposed[initiator], entry.documents);
  }

  function applySub(entry, values, callbacks) {
    const { document, model } = entry;
    const members = values.members.map(item => {
      const participant = item.id === '@new' ? callbacks.addModel(document, model.parentElement, 'participant', {}) : document.index.get(item.id);
      if (attribute(participant, 'name') !== item.name.trim()) participant.setAttribute('name', item.name.trim());
      writeMultiplicity(participant, item.multiplicity);
      return participant;
    });
    const initiating = members[values.initiator];
    setReference(document, model, 'initiatingParticipantRef', initiating);
    const subsequent = Array.from(model.children).find(child => child.namespaceURI === MODEL &&
      !['documentation', 'extensionElements', 'auditing', 'monitoring', 'categoryValueRef', 'incoming', 'outgoing',
        'participantRef'].includes(child.localName));
    setRefs(document, model, 'participantRef', members, subsequent);
    if (values.loop !== (attribute(model, 'loopType') || 'None')) model.setAttribute('loopType', values.loop);
    const bands = writeBands(entry, members, initiating, null, callbacks);
    document.changed = true;
    reindex(document);
    return bands;
  }

  function callTargetChoices(entry) {
    const root = entry.document.xml.documentElement;
    const choices = children(root, MODEL, 'choreography').concat(children(root, MODEL, 'globalChoreographyTask'))
      .map(node => [id(node), name(node)]);
    const declared = children(root, MODEL, 'import').filter(node => attribute(node, 'importType') === MODEL);
    for (const declaration of declared) {
      const namespace = attribute(declaration, 'namespace');
      const prefix = namespace && entry.model.lookupPrefix(namespace);
      if (!prefix) continue;
      let file;
      try {
        file = entry.documents?.get(importPath(entry.document.path, attribute(declaration, 'location')));
      } catch (error) {
        if (!(error instanceof URIError)) throw error;
      }
      for (const node of file?.index?.values() ?? []) {
        if (!isGlobal(node) && !local(node, 'choreography')) continue;
        const reference = `${prefix}:${id(node)}`;
        if (targetFor(entry, reference) === node) choices.push([reference, name(node)]);
      }
    }
    return [...new Map(choices)].filter(([reference]) => !targetFor(entry, reference)?.contains(entry.model));
  }

  function callFields(entry, reference, roster) {
    const target = targetFor(entry, reference);
    const existing = children(entry.model, MODEL, 'participantAssociation');
    const exchange = isGlobal(target) && globalExchange(entry, target);
    const title = flow => attribute(member(exchange.document, flow, 'messageRef'), 'name') || attribute(flow, 'name');
    return { target, editableGlobal: exchange && exchange.document === entry.document,
      sameDocumentChoreography: local(target, 'choreography') && target.ownerDocument === entry.document.xml,
      request: exchange ? title(exchange.first) : '', response: exchange ? title(exchange.second) : '',
      mappings: children(target, MODEL, 'participant').map(inner => {
        const association = existing.find(item => participantLink(entry, item, 'innerParticipantRef') === inner);
        const outer = participantLink(entry, association, 'outerParticipantRef');
        return { id: id(inner), name: name(inner), outer: outer ? roster.members.findIndex(row => row.id === id(outer)) : -1 };
      }) };
  }

  function verifyCall(entry, roster, values) {
    const target = targetFor(entry, values.reference);
    const creating = values.reference === '@new';
    if (values.reference && !creating && !target && values.reference !== attribute(entry.model, 'calledChoreographyRef'))
      throw new Error('Choose a choreography or reusable choreography task.');
    if (target?.contains(entry.model)) throw new Error('Choose a choreography outside this call.');
    if (creating || isGlobal(target)) {
      if (roster.members.length !== 2) throw new Error('A call to a reusable choreography task needs two participants.');
      if (values.editGlobal && (!values.title.trim() || !values.request.trim()))
        throw new Error('Enter a reusable task name and initiating message.');
      if (!values.editGlobal && creating) throw new Error('Enter the new reusable task details.');
      if (!creating && values.editGlobal) {
        const { document, initiating, first, second, flows } = globalExchange(entry, target);
        const participants = children(target, MODEL, 'participant');
        const responding = participants.find(participant => participant !== initiating);
        if (document !== entry.document || participants.length !== 2 || !participants.includes(initiating) ||
            flows.length !== Number(Boolean(first)) + Number(Boolean(second)) ||
            first && member(document, first, 'targetRef') !== responding || second && member(document, second, 'sourceRef') !== responding)
          throw new Error('This reusable task has an exchange outside the editable profile.');
      }
    }
    for (const [inner, outer] of values.mappings) {
      if (!children(target, MODEL, 'participant').some(participant => id(participant) === inner) || !roster.members[outer])
        throw new Error('Map only participants of the called choreography and its caller.');
    }
    if (new Set(values.mappings.map(([, outer]) => outer)).size !== values.mappings.length)
      throw new Error('Each called participant must map to a distinct caller participant.');
    if (isGlobal(target)) {
      const { initiating } = globalExchange(entry, target);
      if (values.mappings.some(([inner, outer]) => (inner === id(initiating)) !== (outer === roster.initiator)))
        throw new Error('Map the called initiator to the initiating participant of this call.');
    }
    const callers = roster.members.map(member => member.id);
    verifyNeighbors(entry.document, entry.model, callers,
      callers[roster.initiator], entry.documents, { activity: entry.model, target, mappings: values.mappings, callers });
    return target;
  }

  function writeGlobal(entry, target, values, callers, initiator, addModel) {
    const { document } = entry;
    const global = target ?? addModel(document, document.xml.documentElement, 'globalChoreographyTask', {});
    const participants = target ? children(global, MODEL, 'participant') : callers.map(caller =>
      addModel(document, global, 'participant', { name: name(caller) }));
    const current = globalExchange(entry, global);
    const first = target ? current.initiating : participants[initiator];
    const second = participants.find(participant => participant !== first);
    if (!first || !second || participants.length !== 2) return global;
    global.setAttribute('name', values.title.trim());
    setReference(document, global, 'initiatingParticipantRef', first);
    writeMessage(document, global, global, current.first, first, second, values.request.trim(), addModel);
    if (values.response.trim()) writeMessage(document, global, global, current.second, second, first, values.response.trim(), addModel);
    else current.second?.remove();
    return global;
  }

  function writeCallMappings(entry, reference, target, mappings, callers, addModel) {
    const existing = children(entry.model, MODEL, 'participantAssociation');
    const roster = children(target, MODEL, 'participant');
    const externalPrefix = target.ownerDocument !== entry.document.xml ? reference.split(':')[0] + ':' : '';
    const retained = new Set();
    for (const [inner, index] of mappings) {
      const participant = roster.find(node => id(node) === inner);
      const association = existing.find(node => participantLink(entry, node, 'innerParticipantRef') === participant) ??
        addModel(entry.document, entry.model, 'participantAssociation', {});
      retained.add(association);
      const links = [['innerParticipantRef', participant, externalPrefix], ['outerParticipantRef', callers[index], '']];
      if (links.every(([key, node]) => participantLink(entry, association, key) === node)) continue;
      for (const [key, node, prefix] of links) {
        const current = child(association, MODEL, key);
        const same = current && participantLink(entry, association, key) === node;
        association.removeAttribute(key);
        const ref = current ?? association.appendChild(create(association, MODEL, 'bpmn', key));
        if (!same) ref.textContent = prefix + id(node);
      }
      association.insertBefore(child(association, MODEL, 'innerParticipantRef'), child(association, MODEL, 'outerParticipantRef'));
    }
    for (const association of existing) if (!retained.has(association)) association.remove();
  }

  function applyCall(entry, roster, values, target, callbacks) {
    const previous = targetFor(entry);
    const newBands = applySub(entry, roster, callbacks);
    const { document, model } = entry;
    const callers = refs(document, model, 'participantRef');
    const creating = values.reference === '@new';
    const global = values.editGlobal && (creating || callFields(entry, values.reference, roster).editableGlobal);
    const chosen = global ? writeGlobal(entry, target, values, callers, roster.initiator, callbacks.addModel) : target;
    const reference = creating ? id(chosen) : values.reference;
    if (reference) model.setAttribute('calledChoreographyRef', reference);
    else model.removeAttribute('calledChoreographyRef');
    if (chosen) {
      const mappings = creating ? children(chosen, MODEL, 'participant').map((participant, index) => [id(participant), index]) : values.mappings;
      writeCallMappings(entry, reference, chosen, mappings, callers, callbacks.addModel);
    } else if (!reference) children(model, MODEL, 'participantAssociation').forEach(node => node.remove());
    if (isGlobal(chosen) || isGlobal(previous) && chosen) newBands.forEach((band, index) => {
      const shown = isGlobal(chosen) && (index === roster.initiator ? values.showRequest : values.showResponse);
      if (shown !== ['true', '1'].includes(attribute(band, 'isMessageVisible'))) band.setAttribute('isMessageVisible', String(shown));
    });
    reindex(document);
  }

  function contentBounds(entry) {
    const outer = bounds(entry.geometry);
    const bands = (entry.bands ?? []).map(band => bounds(band.geometry)).sort((a, b) => a.y - b.y);
    let gap = bands.length < 2 ? outer : { ...outer, height: 0 };
    for (let i = 1; i < bands.length; i += 1) {
      const y = bands[i - 1].y + bands[i - 1].height;
      const height = bands[i].y - y;
      if (height > gap.height) gap = { ...outer, y, height };
    }
    return gap;
  }

  function centerText(svg, label, box, className) {
    const text = svg('text', { x: box.x + box.width / 2, y: box.y + box.height / 2,
      'text-anchor': 'middle', 'dominant-baseline': 'central', class: className });
    text.textContent = label;
    return text;
  }

  function messageBox(box, bottom) {
    return { x: box.x + box.width / 2 - 12, y: bottom ? box.y + box.height + 16 : box.y - 31, width: 24, height: 15 };
  }

  function messageGeometry(band, box, index, length) {
    const kind = attribute(band.element, 'participantBandKind');
    return messageBox(box, kind ? kind.startsWith('bottom_') : index === length - 1);
  }

  function decorate(group, svg, band, box, index, state, offset, clipId) {
    const current = bounds(band.geometry);
    const rect = { ...current, x: current.x + offset.x, y: current.y + offset.y };
    const sender = state.initiating === band.model;
    const flow = sender ? state.first : state.second;
    const badge = state.shown(band.model) && flow;
    const label = bounds(band.labelBounds);
    const note = label ? { ...label, x: label.x + offset.x, y: label.y + offset.y } : rect;
    const ink = svg('g', { 'data-participant-band': id(band.model), 'data-initiating': String(sender), 'clip-path': `url(#${clipId})` });
    ink.append(svg('rect', { ...rect, class: sender ? 'choreography-band' : 'choreography-band responding' }));
    const inPool = children(band.collaboration, MODEL, 'participantAssociation').some(link =>
      participantLink(band, link, 'innerParticipantRef') === band.model && participantLink(band, link, 'outerParticipantRef'));
    if (!inPool) ink.append(centerText(svg, name(band.model), note, 'choreography-participant-label'));
    const { maximum } = multiplicity(band.model);
    if (!maximum || Number(maximum) > 1) {
      const x = rect.x + rect.width / 2, y = rect.y + rect.height - 3;
      const path = [-3, 0, 3].map(dx => `M ${x + dx},${y - 5} v 5`).join(' ');
      ink.append(svg('path', { class: 'choreography-loop-marker choreography-multiplicity', d: path }));
    }
    group.append(ink);
    if (!badge) return;
    const icon = messageGeometry(band, rect, index, state.bands.length);
    const bottom = icon.y > box.y;
    const mid = icon.x + icon.width / 2;
    const y = bottom ? rect.y + rect.height : rect.y;
    const end = bottom ? icon.y : icon.y + icon.height;
    const message = svg('g', { 'data-choreography-message': id(flow), 'data-initiating': String(sender) });
    message.append(svg('line', { x1: mid, x2: mid, y1: y, y2: end, class: 'choreography-message-tether' }),
      svg('rect', { ...icon, class: sender ? 'choreography-message' : 'choreography-message responding' }),
      svg('path', { d: `M ${icon.x},${icon.y} L ${mid},${icon.y + 8} L ${icon.x + icon.width},${icon.y}`,
        class: 'choreography-envelope' }),
      centerText(svg, name(member(state.exchange?.document ?? band.document, flow, 'messageRef')) || name(flow),
        { x: icon.x, y: bottom ? icon.y + icon.height + 9 : icon.y - 9, width: icon.width, height: 0 },
        'choreography-message-label'));
    group.append(message);
  }

  function draw(svg, group, entry, box) {
    const original = bounds(entry.geometry);
    const offset = { x: box.x - original.x, y: box.y - original.y };
    const state = taskState(entry);
    const clipId = `choreography-bands-${group.getAttribute('data-entry')}`;
    const clip = svg('clipPath', { id: clipId });
    clip.append(svg('rect', { ...box, rx: 9 }));
    group.append(svg('rect', { ...box, rx: 9, class: 'shape choreography-outline' }), clip);
    state.bands.forEach((band, index) => decorate(group, svg, band, box, index, state, offset, clipId));
    const call = isCall(entry.model);
    group.append(svg('rect', { ...box, rx: 9, class: call ? 'choreography-border call' : 'choreography-border' }));
    const middle = contentBounds(entry);
    const y = middle.y + middle.height + offset.y - 9;
    const x = box.x + box.width / 2;
    const loop = attribute(entry.model, 'loopType');
    let path;
    if (loop === 'Standard') path = `M ${x + 4},${y - 2} a 5,5 0 1 0 0,5 m -3,-1 h 3 v 3`;
    if (loop === 'MultiInstanceParallel') path = [-4, 0, 4].map(dx => `M ${x + dx},${y - 4} v 8`).join(' ');
    if (loop === 'MultiInstanceSequential') path = [-3, 0, 3].map(dy => `M ${x - 5},${y + dy} h 10`).join(' ');
    if (path) group.append(svg('path', { class: 'choreography-loop-marker', d: path }));
    const collapsedCall = call && local(state.target, 'choreography') && !expanded(entry);
    if (isSub(entry.model) && !expanded(entry) || collapsedCall) {
      const center = path ? x + 17 : x;
      group.append(svg('rect', { x: center - 5, y: y - 5, width: 10, height: 10, class: 'choreography-marker' }),
        svg('path', { class: 'choreography-loop-marker', d: `M ${center - 3},${y} h 6 M ${center},${y - 3} v 6` }));
    }
  }

  function decorations(entry) {
    const state = taskState(entry);
    const points = [];
    for (const [index, band] of state.bands.entries()) {
      if (!state.shown(band.model) || !(state.initiating === band.model ? state.first : state.second)) continue;
      const icon = messageGeometry(band, bounds(band.geometry), index, state.bands.length);
      points.push({ x: icon.x - 60, y: icon.y - 10 }, { x: icon.x + 84, y: icon.y + icon.height + 10 });
    }
    return points;
  }

  return { isTask, isSub, isScope, isActivity, isCall, isGlobal, expanded, membersFor, multiplicity, initialize, verify, verifySub, apply, applySub,
    subFields, fields, callTargetChoices, callFields, verifyCall, applyCall, verifySequence, verifyTimerEdit, linkDefinition, addLink,
    syncLinks, verifyLinkEdit, verifyBoundaryTimer, verifyChoreographyDataVisibility, contentBounds, draw, decorations };
})();
