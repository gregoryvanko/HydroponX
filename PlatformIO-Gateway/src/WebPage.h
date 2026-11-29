#pragma once

// Tableau de bord servi sur "/" : dernières mesures reçues par CAN et pilotage
// des relais. Mise à jour en direct par le WebSocket "/ws" d'ESPConnect.
//
// Protocole WebSocket (texte) :
//  - page → passerelle : "get"                     demande l'état complet
//                        "relay1:on" / "relay1:off" (idem relay2)
//  - passerelle → page : objet JSON d'état (voir envoyerEtat() dans main.cpp)

const char DASHBOARD_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="fr">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>HydroponX</title>
<style>
:root{--bg:#f3f5f7;--card:#fff;--text:#1d2329;--muted:#6b7680;--line:#e1e5e9;
--ok:#1f9d55;--warn:#d97706;--err:#dc2626;--on:#2563eb}
@media (prefers-color-scheme:dark){:root{--bg:#14181c;--card:#1e2328;--text:#e6e9ec;
--muted:#9aa4ad;--line:#2d343a;--on:#3b82f6}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);
font:15px/1.4 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}
main{max-width:760px;margin:0 auto;padding:16px}
header{display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap}
h1{font-size:22px;margin:4px 0}
h2{font-size:13px;text-transform:uppercase;letter-spacing:.06em;color:var(--muted);margin:22px 0 8px}
.pill{display:inline-flex;align-items:center;gap:6px;font-size:13px;padding:4px 10px;
border-radius:99px;background:var(--card);border:1px solid var(--line)}
.dot{width:8px;height:8px;border-radius:50%;background:var(--muted)}
.ok .dot{background:var(--ok)}.err .dot{background:var(--err)}.warn .dot{background:var(--warn)}
.info{margin-top:10px;color:var(--muted);font-size:14px}
.info b{color:var(--text);font-weight:600}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:12px}
.card{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:14px 16px}
.label{color:var(--muted);font-size:13px}
.value{font-size:30px;font-weight:600;margin:4px 0 2px;font-variant-numeric:tabular-nums}
.value small{font-size:15px;font-weight:400;color:var(--muted);margin-left:3px}
.time{color:var(--muted);font-size:12px}
.relay{display:flex;align-items:center;justify-content:space-between;gap:12px}
.relay .state{font-size:13px;color:var(--muted)}
.relay.on .state{color:var(--on);font-weight:600}
button{font:inherit;font-weight:600;border:0;border-radius:8px;padding:10px 18px;
cursor:pointer;background:var(--line);color:var(--text);min-width:96px}
.relay.on button{background:var(--on);color:#fff}
button:disabled{opacity:.5;cursor:default}
.tank-row{display:flex;align-items:center;gap:14px;margin:6px 0 4px}
.tank{position:relative;width:46px;height:60px;flex:none;border:2px solid var(--muted);
border-top-width:1px;border-radius:3px 3px 10px 10px;overflow:hidden;background:var(--bg)}
.tank .water{position:absolute;left:0;right:0;bottom:0;height:0;
background:linear-gradient(#60a5fa,#2563eb);border-top:2px solid #bfdbfe;transition:height .6s}
.tank .water.empty{border-top:0}
.tank i{position:absolute;right:0;width:8px;border-top:1px solid var(--muted);opacity:.6}
h3{font-size:16px;margin:0 0 12px;padding-bottom:10px;border-bottom:1px solid var(--line)}
.card .grid{gap:20px}
.bar{height:8px;border-radius:99px;background:var(--line);overflow:hidden;margin:6px 0 8px}
.bar div{height:100%;width:0;background:var(--on);transition:width .4s}
.field{display:block;margin-bottom:10px}
.field input{display:block;width:100%;margin-top:4px;font:inherit;padding:8px 10px;
border:1px solid var(--line);border-radius:8px;background:var(--bg);color:var(--text)}
main form button{margin-top:12px;background:var(--on);color:#fff;width:100%}
.stack .card+.card{margin-top:12px}
.gauge{display:block;width:100%;max-width:150px;margin:2px auto 4px}
.gauge .track{stroke:var(--line)}
.gauge .arc{stroke:var(--on);transition:stroke-dasharray .6s}
.gauge .arc.out{stroke:var(--err)}
.gauge .val{font-size:21px;font-weight:600;fill:var(--text)}
.gauge .unit{font-size:10px;fill:var(--muted)}
.gauge .lim{font-size:9px;fill:var(--muted)}
.msg{margin-top:8px;font-size:13px;min-height:1.2em}
.msg.ok{color:var(--ok)}.msg.err{color:var(--err)}
footer{margin-top:24px;font-size:12px;color:var(--muted);text-align:center}
footer a{color:inherit}
</style>
</head>
<body>
<main>
<header>
  <h1>HydroponX</h1>
  <span id="ws" class="pill"><span class="dot"></span><span>Connexion…</span></span>
</header>
<div class="info">
  Broker MQTT :
  <span id="mqtt" class="pill" style="margin-left:6px"><span class="dot"></span><span>—</span></span>
</div>
<div class="info">
  Dernier message CAN : <b id="lastCan">—</b>
  <span id="can" class="pill" style="margin-left:6px"><span class="dot"></span><span>—</span></span>
</div>

<h2>Capteurs</h2>
<div class="grid">
  <div class="card"><div class="label">Température de l'eau</div>
    <svg class="gauge" viewBox="0 0 120 76" role="img" aria-label="Jauge de température">
      <path class="track" d="M12 62 A48 48 0 0 1 108 62" fill="none" stroke-width="10" stroke-linecap="round"/>
      <path class="arc" id="tempArc" d="M12 62 A48 48 0 0 1 108 62" fill="none" stroke-width="10"
        stroke-linecap="round" pathLength="100" stroke-dasharray="0 100"/>
      <text class="val" x="60" y="50" text-anchor="middle" id="temp">—</text>
      <text class="unit" x="60" y="63" text-anchor="middle" id="tempUnit"></text>
      <text class="lim" x="12" y="75" text-anchor="middle" id="tempMinLbl"></text>
      <text class="lim" x="108" y="75" text-anchor="middle" id="tempMaxLbl"></text>
    </svg>
    <div class="time" id="tTemp"></div></div>
  <div class="card"><div class="label">Conductivité (EC)</div>
    <svg class="gauge" viewBox="0 0 120 76" role="img" aria-label="Jauge de conductivité">
      <path class="track" d="M12 62 A48 48 0 0 1 108 62" fill="none" stroke-width="10" stroke-linecap="round"/>
      <path class="arc" id="ecArc" d="M12 62 A48 48 0 0 1 108 62" fill="none" stroke-width="10"
        stroke-linecap="round" pathLength="100" stroke-dasharray="0 100"/>
      <text class="val" x="60" y="50" text-anchor="middle" id="ec">—</text>
      <text class="unit" x="60" y="63" text-anchor="middle" id="ecUnit"></text>
      <text class="lim" x="12" y="75" text-anchor="middle" id="ecMinLbl"></text>
      <text class="lim" x="108" y="75" text-anchor="middle" id="ecMaxLbl"></text>
    </svg>
    <div class="time" id="tEc"></div></div>
  <div class="card"><div class="label">Niveau d'eau</div>
    <div class="tank-row">
      <div class="tank" title="Remplissage de la cuve"><div class="water" id="tankWater"></div>
        <i style="bottom:25%"></i><i style="bottom:50%"></i><i style="bottom:75%"></i></div>
      <div class="value"><span id="levelPct">—</span><small>%</small></div>
    </div>
    <div class="time" id="tLevel"></div></div>
  <div class="card"><div class="label">Retour d'eau</div>
    <div class="value"><span id="present">—</span></div><div class="time" id="tPresent"></div></div>
</div>

<h2>Relais</h2>
<div class="grid">
  <div class="card relay" id="relay1"><div><div class="label">Relais 1</div><div class="state">—</div></div>
    <button data-relay="1" disabled>—</button></div>
  <div class="card relay" id="relay2"><div><div class="label">Relais 2</div><div class="state">—</div></div>
    <button data-relay="2" disabled>—</button></div>
</div>

<h2>Configuration</h2>
<div class="stack">
<div class="card">
  <h3>Niveau eau</h3>
  <div class="grid">
  <div>
    <div class="label">Niveau mesuré (distance capteur → eau)</div>
    <div class="value"><span id="cfgLevel">—</span><small>cm</small></div>
    <div class="label" style="margin-top:10px">Remplissage de la cuve</div>
    <div class="value"><span id="cfgPct">—</span><small>%</small></div>
    <div class="bar"><div id="cfgBar"></div></div>
    <div class="time" id="cfgHint"></div>
  </div>
  <form id="cfgForm">
    <label class="field"><span class="label">Niveau haut — cuve pleine (cm)</span>
      <input id="lvlHigh" type="number" min="1" max="500" step="0.1" required></label>
    <label class="field"><span class="label">Niveau bas — cuve vide (cm)</span>
      <input id="lvlLow" type="number" min="1" max="500" step="0.1" required></label>
    <div class="time">Distances mesurées depuis le capteur, en haut de la cuve.</div>
    <button type="submit" id="cfgSave" disabled>Enregistrer</button>
    <div class="msg" id="cfgMsg"></div>
  </form>
  </div>
</div>

<div class="card">
  <h3>Température eau</h3>
  <div class="grid">
  <div>
    <div class="label">Température mesurée</div>
    <div class="value"><span id="tempCfgVal">—</span><small>°C</small></div>
    <div class="time" id="tempHint"></div>
  </div>
  <form id="tempForm">
    <label class="field"><span class="label">Température min de la jauge (°C)</span>
      <input id="tempMin" type="number" min="-20" max="80" step="0.1" required></label>
    <label class="field"><span class="label">Température max de la jauge (°C)</span>
      <input id="tempMax" type="number" min="-20" max="80" step="0.1" required></label>
    <button type="submit" id="tempSave" disabled>Enregistrer</button>
    <div class="msg" id="tempMsg"></div>
  </form>
  </div>
</div>

<div class="card">
  <h3>Conductivité eau</h3>
  <div class="grid">
  <div>
    <div class="label">Conductivité mesurée</div>
    <div class="value"><span id="ecCfgVal">—</span><small>µS/cm</small></div>
    <div class="time" id="ecHint"></div>
  </div>
  <form id="ecForm">
    <label class="field"><span class="label">Conductivité min de la jauge (µS/cm)</span>
      <input id="ecMin" type="number" min="0" max="10000" step="1" required></label>
    <label class="field"><span class="label">Conductivité max de la jauge (µS/cm)</span>
      <input id="ecMax" type="number" min="0" max="10000" step="1" required></label>
    <button type="submit" id="ecSave" disabled>Enregistrer</button>
    <div class="msg" id="ecMsg"></div>
  </form>
  </div>
</div>
</div>

<footer><a href="/status">Statut Wi-Fi / MQTT</a></footer>
</main>

<script>
(function () {
  var ws = null, connected = false, relays = { 1: false, 2: false };
  var MQTT_STATES = {
    connected:  ['ok',   'Connecté'],
    connecting: ['warn', 'Connexion…'],
    error:      ['err',  'Erreur'],
    disabled:   ['',     'Désactivé']
  };

  function $(id) { return document.getElementById(id); }

  function setPill(id, cls, text) {
    var el = $(id);
    el.className = 'pill ' + cls;
    el.lastElementChild.textContent = text;
  }

  function setNumber(id, value, decimals) {
    $(id).textContent = (value === null || value === undefined) ? '—' : Number(value).toFixed(decimals);
  }

  function setTime(id, text) {
    $(id).textContent = text ? 'Reçu le ' + text : 'Aucune mesure reçue';
  }

  function setRelay(n, on) {
    relays[n] = on;
    var card = $('relay' + n), btn = card.querySelector('button');
    card.classList.toggle('on', on);
    card.querySelector('.state').textContent = on ? 'En marche' : 'Arrêté';
    btn.textContent = on ? 'Arrêter' : 'Démarrer';
    btn.disabled = !connected;
  }

  function render(s) {
    renderGauge('temp', s);
    renderGauge('ec', s);
    setNumber('levelPct', s.levelPct, 0);
    var pct = s.levelPct === null ? 0 : s.levelPct;
    $('tankWater').style.height = pct + '%';
    $('tankWater').classList.toggle('empty', s.levelPct === null);
    $('present').textContent = (s.present === null) ? '—' : (s.present ? 'Oui' : 'Non');
    setTime('tTemp', s.tTemp);
    setTime('tEc', s.tEc);
    setTime('tLevel', s.tLevel);
    setTime('tPresent', s.tPresent);

    $('lastCan').textContent = s.lastCan || (s.timeSynced ? 'aucun' : 'heure non synchronisée');
    if (!s.lastCan && s.timeSynced) setPill('can', 'warn', 'En attente');
    else setPill('can', s.canOk ? 'ok' : 'err', s.canOk ? 'Capteur OK' : 'Capteur muet');

    var mqtt = MQTT_STATES[s.mqtt] || MQTT_STATES.disabled;
    setPill('mqtt', mqtt[0], mqtt[1]);

    setRelay(1, !!s.relay1);
    setRelay(2, !!s.relay2);
    renderConfig(s);
    renderGaugeConfig('temp', s);
    renderGaugeConfig('ec', s);
  }

  // ── Jauges en demi-arc (température, conductivité) ──
  // Pour chaque jauge k, l'état contient s[k], s[k + 'Min'] et s[k + 'Max'].
  var GAUGES = {
    temp: { decimals: 1, unit: '°C',    lim: '°',  nom: 'température' },
    ec:   { decimals: 0, unit: 'µS/cm', lim: '',   nom: 'conductivité' }
  };
  var gaugeDirty = { temp: false, ec: false };  // saisie en cours

  function renderGauge(k, s) {
    var g = GAUGES[k], v = s[k], min = s[k + 'Min'], max = s[k + 'Max'];
    var ok = min !== null && max !== null;
    setNumber(k, v, g.decimals);
    $(k + 'Unit').textContent = g.unit;
    $(k + 'MinLbl').textContent = ok ? min + g.lim : '';
    $(k + 'MaxLbl').textContent = ok ? max + g.lim : '';
    var frac = 0, out = false;
    if (ok && v !== null) {
      frac = (v - min) / (max - min);
      out = frac < 0 || frac > 1;
      frac = Math.min(1, Math.max(0, frac));
    }
    $(k + 'Arc').setAttribute('stroke-dasharray', (frac * 100) + ' 100');
    $(k + 'Arc').classList.toggle('out', out);
  }

  function renderGaugeConfig(k, s) {
    var g = GAUGES[k], min = s[k + 'Min'], max = s[k + 'Max'];
    var ok = min !== null && max !== null;
    setNumber(k + 'CfgVal', s[k], g.decimals);
    $(k + 'Hint').textContent = !ok ? 'Renseigner la plage min/max pour afficher la jauge'
      : 'Plage de la jauge : ' + min + ' → ' + max + ' ' + g.unit;
    if (!gaugeDirty[k]) {
      $(k + 'Min').value = ok ? min : '';
      $(k + 'Max').value = ok ? max : '';
    }
    $(k + 'Save').disabled = !connected;
  }

  function showMsg(id, ok, text) {
    var el = $(id);
    el.className = 'msg ' + (ok ? 'ok' : 'err');
    el.textContent = text;
  }

  Object.keys(GAUGES).forEach(function (k) {
    var dirty = function () { gaugeDirty[k] = true; };
    $(k + 'Min').addEventListener('input', dirty);
    $(k + 'Max').addEventListener('input', dirty);
    $(k + 'Form').addEventListener('submit', function (e) {
      e.preventDefault();
      var min = parseFloat($(k + 'Min').value), max = parseFloat($(k + 'Max').value);
      if (isNaN(min) || isNaN(max)) return showMsg(k + 'Msg', false, 'Saisir deux valeurs');
      if (max <= min) return showMsg(k + 'Msg', false, 'Le max doit être supérieur au min');
      if (!connected) return showMsg(k + 'Msg', false, 'Non connecté');
      $(k + 'Save').disabled = true;
      ws.send(k + 'cfg:' + min + ':' + max);
    });
  });

  // ── Configuration de la cuve ──
  var cfgDirty = false;  // saisie en cours : ne pas écraser les champs

  function renderConfig(s) {
    setNumber('cfgLevel', s.level, 1);
    setNumber('cfgPct', s.levelPct, 0);
    $('cfgBar').style.width = (s.levelPct === null ? 0 : s.levelPct) + '%';
    var configured = s.lvlHigh !== null && s.lvlLow !== null;
    $('cfgHint').textContent = !configured ? 'Renseigner les niveaux haut et bas pour calculer le remplissage'
      : (s.level === null ? 'Aucune mesure de niveau reçue' : 'Plage : ' + s.lvlHigh + ' cm (pleine) → ' + s.lvlLow + ' cm (vide)');
    if (!cfgDirty) {
      $('lvlHigh').value = s.lvlHigh === null ? '' : s.lvlHigh;
      $('lvlLow').value = s.lvlLow === null ? '' : s.lvlLow;
    }
    $('cfgSave').disabled = !connected;
  }

  function cfgMessage(ok, text) {
    var el = $('cfgMsg');
    el.className = 'msg ' + (ok ? 'ok' : 'err');
    el.textContent = text;
  }

  $('lvlHigh').addEventListener('input', function () { cfgDirty = true; });
  $('lvlLow').addEventListener('input', function () { cfgDirty = true; });

  $('cfgForm').addEventListener('submit', function (e) {
    e.preventDefault();
    var high = parseFloat($('lvlHigh').value), low = parseFloat($('lvlLow').value);
    if (!(high > 0) || !(low > 0)) return cfgMessage(false, 'Saisir deux valeurs positives');
    if (low <= high) return cfgMessage(false, 'Le niveau bas (cuve vide) doit être une distance plus grande que le niveau haut');
    if (!connected) return cfgMessage(false, 'Non connecté');
    $('cfgSave').disabled = true;
    ws.send('config:' + high + ':' + low);
  });

  function onCfgResult(d) {
    if (GAUGES[d.cfgTarget]) {
      var k = d.cfgTarget;
      showMsg(k + 'Msg', d.cfgResult, d.cfgMessage);
      if (d.cfgResult) gaugeDirty[k] = false;
      $(k + 'Save').disabled = !connected;
      return;
    }
    cfgMessage(d.cfgResult, d.cfgMessage);
    if (d.cfgResult) cfgDirty = false;
    $('cfgSave').disabled = !connected;
  }

  function connect() {
    ws = new WebSocket('ws://' + location.host + '/ws');
    ws.onopen = function () {
      connected = true;
      setPill('ws', 'ok', 'Connecté');
      ws.send('get');
    };
    ws.onmessage = function (e) {
      var d;
      try { d = JSON.parse(e.data); } catch (err) { return console.warn('Message ignoré', e.data); }
      if (d.cfgResult !== undefined) onCfgResult(d); else render(d);
    };
    ws.onclose = function () {
      connected = false;
      setPill('ws', 'err', 'Déconnecté');
      setRelay(1, relays[1]);
      setRelay(2, relays[2]);
      $('cfgSave').disabled = true;
      $('tempSave').disabled = true;
      $('ecSave').disabled = true;
      setTimeout(connect, 2000);
    };
    ws.onerror = function () { ws.close(); };
  }

  document.querySelectorAll('button[data-relay]').forEach(function (btn) {
    btn.addEventListener('click', function () {
      var n = btn.getAttribute('data-relay');
      if (!connected) return;
      btn.disabled = true;  // réactivé à la réception du nouvel état
      ws.send('relay' + n + ':' + (relays[n] ? 'off' : 'on'));
    });
  });

  connect();
})();
</script>
</body>
</html>)rawliteral";
