#pragma once

namespace raftdb_identity_dashboard {
inline constexpr char html[] = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>RaftDB · Cluster identity</title>
<style>
:root{color-scheme:light dark;--page:#f4f6fb;--card:#fff;--text:#14213a;--muted:#4b5970;--line:#c8d2e0;--accent:#234bb4}
@media(prefers-color-scheme:dark){:root{--page:#142038;--card:#1c2943;--text:#f1f5ff;--muted:#b7c5dd;--line:#4e6080;--accent:#adc1ff}}
*{box-sizing:border-box}body{margin:0;background:var(--page);color:var(--text);font:1rem/1.5 system-ui,sans-serif}
main{max-width:76rem;margin:auto;padding:clamp(1rem,4vw,3rem)}h1,h2,p{margin:0}h1{font-size:clamp(1.75rem,4vw,2.5rem);line-height:1.15}
header p,.hint,.muted{color:var(--muted)}header p{margin-top:.6rem}
section,form{margin-top:1.4rem;padding:clamp(1rem,2.5vw,1.5rem);background:var(--card);border:1px solid var(--line);border-radius:.65rem}
form label{display:block;font-weight:650} .controls{display:flex;flex-wrap:wrap;gap:.7rem;margin-top:.35rem}
input,button{font:inherit;border:1px solid var(--line);border-radius:.35rem;padding:.53rem .75rem;min-height:2.55rem}
input{flex:1 1 17rem;min-width:0;background:var(--page);color:var(--text)}button{background:var(--accent);color:var(--card);font-weight:650;cursor:pointer}
button:disabled{opacity:.65;cursor:default}:focus-visible{outline:2px solid var(--accent);outline-offset:3px}
.hint{font-size:.875rem;margin-top:.5rem}#status{margin-top:.75rem;font-weight:600;min-height:1.5rem}
dl{display:grid;grid-template-columns:repeat(auto-fit,minmax(10rem,1fr));gap:1rem;margin:1rem 0}dt{font-size:.82rem;color:var(--muted)}dd{margin:0;font-weight:650;overflow-wrap:anywhere}
.table-wrap{overflow:auto}table{width:100%;border-collapse:collapse;min-width:48rem;text-align:left}th,td{padding:.75rem;border-bottom:1px solid var(--line);vertical-align:top}thead th{font-size:.84rem;color:var(--muted)}tbody tr:last-child>*{border-bottom:0}code{font-size:.8rem;overflow-wrap:anywhere;white-space:normal}small{display:block;color:var(--muted)}
</style>
<script src="/identity.js" defer></script>
</head>
<body>
<main>
 <header><h1>RaftDB cluster identity</h1><p>Inspect committed membership and peer credentials.</p></header>
 <form id="lookup" method="post" autocomplete="off">
  <label for="token">Security administrator token</label>
  <div class="controls"><input id="token" type="password" required maxlength="8192" spellcheck="false" autocomplete="off" aria-describedby="access-hint"><button type="submit" disabled>Read cluster status</button></div>
  <p class="hint" id="access-hint">Open this page on the current leader. Enter the token for each read.</p>
  <p id="status" role="status">Enter a token to load status.</p>
 </form>
 <section id="snapshot" aria-labelledby="cluster" hidden>
  <h2 id="cluster">Committed cluster status</h2>
  <dl id="summary"></dl>
  <div class="table-wrap" tabindex="0" role="region" aria-label="Peer identity table">
   <table><thead><tr><th scope="col">Slot</th><th scope="col">Membership</th><th scope="col">Credential</th><th scope="col">Epoch</th><th scope="col">Active certificate</th><th scope="col">Staged certificate</th></tr></thead><tbody id="peers"></tbody></table>
  </div>
 </section>
</main>
</body>
</html>
)HTML";

inline constexpr char script[] = R"JS('use strict';
const form = document.getElementById('lookup');
const tokenField = document.getElementById('token');
const button = form.querySelector('button');
const status = document.getElementById('status');
const snapshot = document.getElementById('snapshot');
const summary = document.getElementById('summary');
const peers = document.getElementById('peers');

function item(tag, value) {
    const element = document.createElement(tag);
    element.textContent = value;
    return element;
}

function fingerprintCell(certificate, key) {
    const cell = document.createElement('td');
    if (/^0{64}$/.test(certificate)) {
        cell.textContent = '—';
    } else {
        cell.append(item('code', certificate), item('small', 'Public key'), item('code', key));
    }
    return cell;
}

function render(body) {
    const registry = body.identityRegistry;
    if (!registry || !Array.isArray(registry.records) || registry.records.length !== body.slots) {
        throw new Error('The server did not return an identity registry.');
    }
    let policy = 'Unknown';
    if (registry.transportPolicy === 'committed-credentials') policy = 'Committed credentials';
    else if (registry.transportPolicy === 'genesis-pins') policy = 'Genesis pins';
    const metrics = [
        ['Cluster ID', registry.clusterId],
        ['Responding slot', body.id],
        ['Configuration index', body.committedConfigIndex],
        ['Commit index', body.commit],
        ['Identity applied index', registry.appliedIndex],
        ['Credential policy', policy]
    ];
    for (const [label, value] of metrics) {
        const group = document.createElement('div');
        group.append(item('dt', label), item('dd', value));
        summary.append(group);
    }
    for (const record of registry.records) {
        const bit = 1 << record.slot;
        const configured = !/^0{64}$/.test(record.activeFingerprint);
        const staged = !/^0{64}$/.test(record.stagedFingerprint);
        const oldVoter = Boolean(body.committedVoters & bit);
        const newVoter = Boolean(body.committedJoint & bit);
        let membership = oldVoter ? 'Voter' : 'Outside voter set';
        if (body.committedJoint && oldVoter !== newVoter) membership = oldVoter ? 'Outgoing voter' : 'Incoming voter';
        const credential = record.revoked ? 'Revoked' : !configured ? 'Unconfigured'
            : registry.activeAllowedMask & bit ? (staged ? 'Replacement staged' : 'Active') : 'Blocked';
        const row = document.createElement('tr');
        const slot = item('th', record.slot);
        slot.scope = 'row';
        row.append(slot, item('td', membership), item('td', credential), item('td', record.epoch),
            fingerprintCell(record.activeFingerprint, record.activePublicKeyFingerprint),
            fingerprintCell(record.stagedFingerprint, record.stagedPublicKeyFingerprint));
        peers.append(row);
    }
    snapshot.hidden = false;
}

form.addEventListener('submit', async (event) => {
    event.preventDefault();
    if (button.disabled) return;
    const token = tokenField.value.trim();
    tokenField.value = '';
    button.disabled = true;
    snapshot.hidden = true;
    peers.replaceChildren();
    summary.replaceChildren();
    status.textContent = 'Reading committed status…';
    try {
        const response = await fetch('/v1/membership', {
            headers: {Authorization: 'Bearer ' + token}, credentials: 'omit', cache: 'no-store', redirect: 'error'
        });
        if (response.status === 401) status.textContent = 'The token is invalid or expired.';
        else if (response.status === 403) status.textContent = 'This read requires a security administrator.';
        else if (response.status === 503) status.textContent = 'Committed status is unavailable. Check the leader and quorum.';
        else if (!response.ok) status.textContent = 'The server rejected the status request.';
        else {
            render(await response.json());
            status.textContent = 'Committed status loaded.';
        }
    } catch {
        status.textContent = 'Unable to read cluster status.';
    } finally {
        button.disabled = false;
    }
});
button.disabled = false;
)JS";
}
