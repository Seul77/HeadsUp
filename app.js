import { initializeApp } from 'https://www.gstatic.com/firebasejs/10.12.2/firebase-app.js';
import { getAuth, signInWithEmailAndPassword, onAuthStateChanged } from 'https://www.gstatic.com/firebasejs/10.12.2/firebase-auth.js';
import { getDatabase, ref, onValue, get, set, push, query, limitToLast } from 'https://www.gstatic.com/firebasejs/10.12.2/firebase-database.js';

// Firebase Console > Configuración del proyecto > Tus apps > Web
const firebaseConfig = {
  apiKey: 'AIzaSyC2o2iJ1u57xaFdwuPNbg41vW1amr56pgI', // es la misma Web API Key que usa el ESP32
  authDomain: 'headsup-5e5a1.firebaseapp.com',
  databaseURL: 'https://headsup-5e5a1-default-rtdb.firebaseio.com',
  projectId: 'headsup-5e5a1'
};
const BASE = 'dispositivos/ESP32_001';

// Usuario de la WEB (el segundo que creó en Authentication, no el del ESP32)
const WEB_EMAIL = 'gmzsa7@gmail.com';
const WEB_PASSWORD = 'MiSaKaDi67';

const app = initializeApp(firebaseConfig);
const auth = getAuth(app);
const db = getDatabase(app);
const $ = id => document.getElementById(id);

// ---------- Navegación ----------
const navItems = document.querySelectorAll('.nav-item');
const screens = document.querySelectorAll('.screen');

navItems.forEach(item => {
  item.addEventListener('click', () => {
    navItems.forEach(nav => nav.classList.remove('active'));
    screens.forEach(screen => screen.classList.remove('active'));
    item.classList.add('active');
    $(item.getAttribute('data-target')).classList.add('active');
    $('page-title').textContent = item.textContent.trim();
    // Leaflet no puede medir el mapa mientras su pantalla está oculta
    if (item.getAttribute('data-target') === 'screen-tracking') {
      setTimeout(() => {
        mapa.invalidateSize();
        if (marcador && !mapaCentrado) centrarMapa();
      }, 50);
    }
  });
});

// ---------- Mapa (Leaflet + OpenStreetMap) ----------
const mapa = L.map('map').setView([23.6, -102.5], 5);  // México completo hasta que llegue el GPS
L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png', {
  maxZoom: 19,
  attribution: '&copy; OpenStreetMap'
}).addTo(mapa);

let marcador = null;
let mapaCentrado = false;  // se centra solo con la primera ubicación; después, con el botón "Centrar"

function moverMarcador(lat, lng) {
  if (!marcador) {
    marcador = L.circleMarker([lat, lng], {
      radius: 9, color: '#FFFFFF', weight: 3, fillColor: '#7038D4', fillOpacity: 1
    }).addTo(mapa).bindTooltip('Leo', {
      permanent: true, direction: 'bottom', offset: [0, 10], className: 'map-pin-label'
    });
  } else {
    marcador.setLatLng([lat, lng]);
  }
  if (!mapaCentrado && $('screen-tracking').classList.contains('active')) centrarMapa();
}

function centrarMapa() {
  if (!marcador) return false;
  mapa.setView(marcador.getLatLng(), 17);
  mapaCentrado = true;
  return true;
}

function showToast(msg) {
  const toast = $('toast');
  toast.textContent = msg;
  toast.classList.add('show');
  setTimeout(() => toast.classList.remove('show'), 2800);
}

// ---------- Tiempos relativos ----------
let lastUpdate = 0;   // última lectura del ESP32 (ms epoch)
let lastEv = { 1: null, 2: null };  // último evento de cada sensor

function pintarObstaculos() {
  [[1, 'izq'], [2, 'der']].forEach(([sensor, lado]) => {
    const ev = lastEv[sensor];
    $(`obs-${lado}-dist`).textContent = ev ? `${Math.round(ev.distancia)} cm` : '--';
    $(`obs-${lado}-time`).textContent = ev ? (ev.tiempo > 1e12 ? hace(ev.tiempo) : '') : 'Sin alertas';
  });
}
let lastGps = null;   // { satelites, ts }

function hace(ts) {
  if (!ts) return 'sin datos';
  const s = Math.max(0, Math.round((Date.now() - ts) / 1000));
  if (s < 60) return `hace ${s} s`;
  if (s < 3600) return `hace ${Math.floor(s / 60)} min`;
  return `hace ${Math.floor(s / 3600)} h`;
}

function refreshTimes() {
  const online = lastUpdate && Date.now() - lastUpdate < 15000;
  $('hw-dot').className = `dot ${online ? 'green' : 'red'}`;
  $('hw-status').textContent = online ? 'Conectado' : 'Sin señal';
  $('last-sync').textContent = `Última sinc: ${hace(lastUpdate)}`;
  pintarObstaculos();
  $('gps-meta').textContent = lastGps
    ? `GPS activo • ${lastGps.satelites} satélites${lastGps.ts ? ' • ' + hace(lastGps.ts) : ''}`
    : 'GPS sin señal';
}
setInterval(refreshTimes, 5000);
$('btn-sync').addEventListener('click', () => { refreshTimes(); showToast('🔄 Datos en tiempo real'); });

// ---------- Ajustes (se guardan en Firebase; el ESP32 los lee) ----------
const slider = $('distance-slider');
const distanceValue = $('distance-value');
slider.addEventListener('input', e => distanceValue.textContent = e.target.value);

let selectedTone = 'Agudo';
function setTone(tone) {
  selectedTone = tone;
  document.querySelectorAll('.tone-btn').forEach(b => b.classList.toggle('active', b.dataset.tone === tone));
}
document.querySelectorAll('.tone-btn').forEach(btn => btn.addEventListener('click', () => setTone(btn.dataset.tone)));

$('btn-save-config').addEventListener('click', async () => {
  const payload = {
    distancia_cm: parseInt(slider.value),
    vibracion: $('toggle-vibration').checked,
    tono: selectedTone
  };
  try {
    await set(ref(db, `${BASE}/configuracion`), payload);
    showToast(`✅ Guardado: alerta a ${payload.distancia_cm} cm`);
  } catch (e) {
    showToast('❌ No se pudo guardar');
  }
});

// Localizar lentes: deja un comando que el ESP32 lee y borra
$('btn-locate').addEventListener('click', async () => {
  try {
    await set(ref(db, `${BASE}/comandos/localizar`), true);
    showToast('🔊 Señal enviada a los lentes');
  } catch (e) {
    showToast('❌ No se pudo enviar la señal');
  }
});

$('btn-center-map').addEventListener('click', () =>
  showToast(centrarMapa() ? '📍 Mapa centrado' : '📍 Todavía no hay ubicación del GPS'));

// ---------- Contactos ----------
function contactItem(name, phone, color) {
  const item = document.createElement('div');
  item.className = 'contact-item';
  const avatar = document.createElement('div');
  avatar.className = `contact-avatar ${color}`;
  avatar.textContent = name.charAt(0).toUpperCase();
  const info = document.createElement('div');
  const strong = document.createElement('strong');
  strong.textContent = name;
  const p = document.createElement('p');
  p.textContent = phone;
  info.append(strong, p);
  item.append(avatar, info);
  return item;
}

$('btn-add-contact').addEventListener('click', async () => {
  const name = prompt('Nombre del contacto:');
  const phone = name && prompt('Teléfono:');
  if (!name || !phone) return;
  try {
    await push(ref(db, `${BASE}/contactos`), { name, phone });
    showToast('✅ Contacto agregado');
  } catch (e) {
    showToast('❌ No se pudo agregar');
  }
});

// ---------- Escuchas en tiempo real ----------
let listening = false;
function startListeners() {
  if (listening) return;
  listening = true;

  // Lecturas de los sensores ultrasónicos
  onValue(ref(db, `${BASE}/estadoActual`), snap => {
    const d = snap.val();
    if (!d) return;
    const validas = [d.sensor1, d.sensor2].filter(v => v > 0);
    $('live-distance').textContent = validas.length ? `${Math.round(Math.min(...validas))} cm` : '-- cm';
    if (d.bateria != null) $('hw-battery').textContent = `${d.bateria}%`;
    lastUpdate = d.ultimaActualizacion || Date.now();
    refreshTimes();
  });

  // Último obstáculo del historial
  onValue(query(ref(db, `${BASE}/historial`), limitToLast(50)), snap => {
  lastEv = { 1: null, 2: null };
  snap.forEach(child => {
    const ev = child.val();
    lastEv[ev.sensor] = ev;
  });
  pintarObstaculos();
});

  // GPS
  onValue(ref(db, `${BASE}/ubicacion`), snap => {
    const u = snap.val();
    if (!u || !u.valida) return;
    $('loc-text').textContent = `${u.latitud.toFixed(5)}, ${u.longitud.toFixed(5)}`;
    const link = $('loc-link');
    link.href = `https://www.google.com/maps?q=${u.latitud},${u.longitud}`;
    link.hidden = false;
    moverMarcador(u.latitud, u.longitud);
    lastGps = { satelites: u.satelites, ts: u.actualizado > 1e12 ? u.actualizado : 0 };
    refreshTimes();
  });

  // Configuración guardada anteriormente
  get(ref(db, `${BASE}/configuracion`)).then(snap => {
    const c = snap.val();
    if (!c) return;
    slider.value = c.distancia_cm;
    distanceValue.textContent = c.distancia_cm;
    $('toggle-vibration').checked = !!c.vibracion;
    setTone(c.tono);
  });

  // Contactos
  onValue(ref(db, `${BASE}/contactos`), snap => {
    const list = $('contacts-list');
    list.replaceChildren();
    if (!snap.exists()) {
      list.textContent = 'Aún no hay contactos';
      return;
    }
    let i = 0;
    snap.forEach(child => {
      const { name, phone } = child.val();
      list.append(contactItem(name, phone, i++ % 2 ? 'blue' : 'purple'));
    });
  });
}

// ---------- Sesión automática ----------
onAuthStateChanged(auth, user => {
  $('api-dot').className = `dot ${user ? 'green' : 'yellow'}`;
  $('api-status-text').textContent = user ? 'Conectado a Firebase' : 'Conectando...';
  if (user) startListeners();
});

signInWithEmailAndPassword(auth, WEB_EMAIL, WEB_PASSWORD).catch(() => {
  $('api-dot').className = 'dot red';
  $('api-status-text').textContent = 'Error de sesión';
});
