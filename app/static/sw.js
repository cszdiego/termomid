/* sw.js - Service worker de TermoMID (app instalable / PWA).
   Estrategia "primero la red": siempre se piden datos frescos; la caché solo se usa
   si no hay conexión, para que la app abra aunque se caiga la red.
   La API (/api/...) NUNCA se guarda en caché: los datos de riesgo deben ser actuales. */
const CACHE = "termomid-v1";
const BASICOS = ["/centro", "/ciudadano", "/static/css/estilos.css", "/static/css/centro.css",
  "/static/css/ciudadano.css", "/static/js/comun.js", "/static/js/centro.js", "/static/js/ciudadano.js",
  "/static/iconos/icono-192.png"];

self.addEventListener("install", (e) => {
  e.waitUntil(caches.open(CACHE).then((c) => c.addAll(BASICOS)).then(() => self.skipWaiting()));
});

self.addEventListener("activate", (e) => {
  e.waitUntil(caches.keys().then((llaves) => Promise.all(llaves.filter((k) => k !== CACHE).map((k) => caches.delete(k))))
    .then(() => self.clients.claim()));
});

self.addEventListener("fetch", (e) => {
  const url = new URL(e.request.url);
  if (e.request.method !== "GET" || url.origin !== location.origin || url.pathname.startsWith("/api/")) return;
  e.respondWith(
    fetch(e.request)
      .then((respuesta) => {
        const copia = respuesta.clone();
        caches.open(CACHE).then((c) => c.put(e.request, copia));
        return respuesta;
      })
      .catch(() => caches.match(e.request))
  );
});
