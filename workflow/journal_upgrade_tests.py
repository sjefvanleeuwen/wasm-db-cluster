"""Reopen a v1 database containing application rows and both legacy journal receipt formats."""
import json
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path


with tempfile.TemporaryDirectory() as directory:
    db = Path(directory) / 'legacy.sqlite'

    def command(*args):
        return json.loads(subprocess.check_output([sys.argv[1], str(db), *map(str, args)], text=True))

    command('init')
    app_row = {'instance': 'order', 'revision': 1, 'source': 'business'}
    command('set', 101, 100, 'workflow_events', 'order:1', 0, 'null', json.dumps(app_row))
    with sqlite3.connect(db) as connection:
        for tx, request, table, key, value, operation in [
                (2, -2, 'workflow_events', 'order:1', {'source': 'local-workflow'}, None),
                (3, 73, 'workflow_timers', 'order:due:1', {'source': 'replicated-timer'}, 'workflow'),
                (4, 74, 'workflow_activities', 'order:job:4', {'source': 'replicated-activity'}, 'activity')]:
            payload = json.dumps(value)
            receipt = payload if operation is None else json.dumps({'op': operation})
            connection.execute('INSERT INTO temporal_transactions VALUES(?,?,?,0)', (tx, request, 100 + tx))
            connection.execute('INSERT INTO local_receipts VALUES(?,?,?,?)', (request, tx, receipt, 'applied'))
            connection.execute('INSERT INTO temporal_versions(relation,entity_key,valid_from,tx_from,value_json) '
                               'VALUES(?,?,0,?,?)', (table, key, tx, payload))
        before = connection.execute('SELECT version_id,tx_from,value_json FROM temporal_versions ORDER BY version_id').fetchall()

    for _ in range(2):
        command('init')
        assert command('get', 'workflow_events', 'order:1', 4, 100)[0]['value'] == app_row
        assert command('get', '@operator/workflow_events', 'order:1', 4, 100)[0]['value']['source'] == 'local-workflow'
        assert command('get', 'workflow_timers', 'order:due:1', 4, 100)[0]['value']['source'] == 'replicated-timer'
        assert command('get', 'workflow_activities', 'order:job:4', 4, 100)[0]['value']['source'] == 'replicated-activity'
    with sqlite3.connect(db) as connection:
        after = connection.execute('SELECT version_id,tx_from,value_json FROM temporal_versions ORDER BY version_id').fetchall()
        assert after == before
    print('PASS: legacy journal ownership and ordinary application history survive repeated upgrades')
