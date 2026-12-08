#include <TinyGPSPlus.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// Credenciales WiFi
const char* WIFI_SSID = "El viejón";
const char* WIFI_PASSWORD = "12345678";

// ---- Firebase ----
const char* FIREBASE_API_KEY = "AIzaSyC2o2iJ1u57xaFdwuPNbg41vW1amr56pgI";
const char* FIREBASE_EMAIL = "A01714080@tec.mx";
const char* FIREBASE_PASSWORD = "MiSaKaDi67";
const char* FIREBASE_UID = "u5oov9EV2IVwv4F8sdTjBTneHAi2";
const char* FIREBASE_DATABASE_URL = "https://headsup-5e5a1-default-rtdb.firebaseio.com";

String idToken = "";
String refreshToken = "";

volatile bool firebaseAutenticado = false;
volatile bool baseDatosOk = false;   // true si el último envío a la base de datos funcionó

// ---- Pines ----
const int TRIG1 = 27, ECHO1 = 26;   // Sensor ultrasónico 1 
const int TRIG2 = 25, ECHO2 = 32;   // Sensor ultrasónico 2 
const int MOTORI = 4, MOTORD = 5;                // Motores de vibración
const int LED1 = 18, LED2 = 19, LED3 = 21;   // 1: encendido | 2: WiFi | 3: base de datos
const int GPS_RX = 16;              
const int GPS_TX = 17;           

// ---- Ajustes ----
volatile float distanciaAlerta = 50.0;   // cm, viene de la web
volatile bool vibracionActiva = true;
volatile bool localizarPendiente = false;
unsigned long ultimaLecturaConfig = 0;

// ----  Globales ----
TinyGPSPlus gps;
unsigned long ultimoReporteGPS = 0;
unsigned long ultimoIntentoFirebase = 0;
unsigned long tiempoExpiracionToken = 0;
float d1 = -1;
float d2 = -1;

bool obst1 = false;
bool obst2 = false;

unsigned long ultimoIntentoWiFi = 0;

// ---- Control de tareas ----
TaskHandle_t tareaFirebase;
TaskHandle_t tareaDispositivo;

struct DatosSensores {
  float distancia1;
  float distancia2;
  bool obstaculo1;
  bool obstaculo2;
};

struct HistorialEvento {
  int sensor;
  float distancia;
  unsigned long tiempo;
};

QueueHandle_t colaFirebase;
QueueHandle_t colaHistorial;

// ---- iniciar sesion en firebase ----
bool iniciarSesionFirebase(){

  idToken = "";
  refreshToken = "";
  firebaseAutenticado = false;

  if(WiFi.status()!=WL_CONNECTED){
    Serial.println("No hay conexión WiFi");
    return false;
  }

  WiFiClientSecure cliente;

  cliente.useBuiltinCACertBundle();

  HTTPClient https;

  String url = "https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=";
  url += FIREBASE_API_KEY;

  if (!https.begin(cliente, url)) {
    Serial.println("No se pudo iniciar HTTPS");
    return false;
  }
  https.addHeader("Content-Type", "application/json");

  JsonDocument solicitud;
  solicitud["email"] = FIREBASE_EMAIL;
  solicitud["password"] = FIREBASE_PASSWORD;
  solicitud["returnSecureToken"] = true;

  String cuerpo;
  serializeJson(solicitud, cuerpo);

  int codigoHTTP = https.POST(cuerpo);

  String respuesta = https.getString();
  if (codigoHTTP == 200) {
    JsonDocument datos;
    DeserializationError error = deserializeJson(datos, respuesta);
    if (error) {
      Serial.println("Error al interpretar JSON");
      https.end();
      return false;
    }

    idToken = datos["idToken"].as<String>();
    refreshToken = datos["refreshToken"].as<String>();

    tiempoExpiracionToken = millis() + 3500000;

    String uidRecibido = datos["localId"].as<String>();

    if (uidRecibido != FIREBASE_UID) {
      Serial.println("Error: UID incorrecto");
      idToken = "";
      refreshToken = "";
      https.end();
      return false;
    }

    firebaseAutenticado = true;
    Serial.println("Autenticacion con Firebase exitosa");

    Serial.println("Inicio de sesion exitoso");
    Serial.println("ESP32 autenticado en Firebase");

    https.end();
    return true;

  } else {
    Serial.printf("Error HTTP: %d\n", codigoHTTP);
    Serial.println(respuesta);
    firebaseAutenticado = false;
    https.end();
    return false;
  }  
}

// --- Renovar token de firebase ----
bool renovarTokenFirebase() {

  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }

  if (refreshToken == "") {
    Serial.println("No existe refreshToken");
    firebaseAutenticado = false;
    return false;
  }

  WiFiClientSecure cliente;
  cliente.useBuiltinCACertBundle();

  HTTPClient https;

  String url = "https://securetoken.googleapis.com/v1/token?key=";
  url += FIREBASE_API_KEY;

  if (!https.begin(cliente, url)) {
    Serial.println("No se pudo iniciar HTTPS");
    return false;
  }

  https.addHeader("Content-Type", "application/x-www-form-urlencoded");

  String cuerpo = "grant_type=refresh_token&refresh_token=";
  cuerpo += refreshToken;

  int codigoHTTP = https.POST(cuerpo);

  String respuesta = https.getString();

  if (codigoHTTP == 200) {

    JsonDocument datos;

    DeserializationError error = deserializeJson(datos, respuesta);

    if (error) {
      Serial.println("Error al interpretar respuesta del token");
      https.end();
      return false;
    }

    idToken = datos["id_token"].as<String>();
    refreshToken = datos["refresh_token"].as<String>();

    tiempoExpiracionToken = millis() + 3500000;

    firebaseAutenticado = true;

    Serial.println("Token renovado correctamente");

    https.end();
    return true;

  } else {

    Serial.printf("Error al renovar token: %d\n", codigoHTTP);
    Serial.println(respuesta);

    firebaseAutenticado = false;

    https.end();
    return false;
  }
}

// ---- Medir distancia ----
float medirDistancia(int trig, int echo) {
  digitalWrite(trig, LOW);  delayMicroseconds(2);
  digitalWrite(trig, HIGH); delayMicroseconds(10);
  digitalWrite(trig, LOW);
  long duracion = pulseIn(echo, HIGH, 30000);
  if (duracion == 0) return -1;
  return duracion * 0.0343 / 2;
}

// ---- Obstaculo? ----
bool hayObstaculo(float cm) {
  return cm > 0 && cm <= distanciaAlerta;
}

// ---- Leer GPS ----
void leerGPS() {
  while (Serial2.available()) gps.encode(Serial2.read());
}

// ---- Conectar wifi ----
void conectarWiFi() {

  if (WiFi.status() == WL_CONNECTED) {
    return;
  }

  Serial.println("Intentando conectar a WiFi...");

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  ultimoIntentoWiFi = millis();
}

// ---- Enviar datos a Firebase ----
void enviarDatosFirebase(float d1, float d2, bool obst1, bool obst2) {

  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  if (!firebaseAutenticado || idToken == "") {
    Serial.println("Firebase no esta autenticado");
    return;
  }

  WiFiClientSecure cliente;
  cliente.useBuiltinCACertBundle();

  HTTPClient https;

  String url = String(FIREBASE_DATABASE_URL);
  url += "/dispositivos/ESP32_001/estadoActual.json?auth=";
  url += idToken;

  if (!https.begin(cliente, url)) {
    Serial.println("No se pudo iniciar HTTPS");
    return;
  }

  JsonDocument datos;

  datos["sensor1"] = d1;
  datos["sensor2"] = d2;
  datos["obstaculo1"] = obst1;
  datos["obstaculo2"] = obst2;
  datos["motorIzquierdo"] = obst1;
  datos["motorDerecho"] = obst2;
  datos["ultimaActualizacion"][".sv"] = "timestamp";

  String cuerpo;
  serializeJson(datos, cuerpo);

  https.addHeader("Content-Type", "application/json");

  int codigoHTTP = https.PUT(cuerpo);
  baseDatosOk = (codigoHTTP == 200);

  if (codigoHTTP == 200) {
    Serial.println("Datos enviados correctamente a Firebase");
  } else {
    Serial.printf("Error al enviar datos: %d\n", codigoHTTP);
    Serial.println(https.getString());
  }

  https.end();  
}

// ---- Enviar eventos a firebase
bool enviarEventoFirebase(HistorialEvento evento) {

  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }

  if (!firebaseAutenticado || idToken == "") {
    return false;
  }

  WiFiClientSecure cliente;
  cliente.useBuiltinCACertBundle();

  HTTPClient https;

  String url = String(FIREBASE_DATABASE_URL);
  url += "/dispositivos/ESP32_001/historial.json?auth=";
  url += idToken;

  if (!https.begin(cliente, url)) {
    Serial.println("No se pudo iniciar HTTPS para el historial");
    return false;
  }

  JsonDocument datos;

  datos["sensor"] = evento.sensor;
  datos["distancia"] = evento.distancia;
  datos["tiempo"][".sv"] = "timestamp";
  datos["tipo"] = "obstaculo";

  String cuerpo;
  serializeJson(datos, cuerpo);

  https.addHeader("Content-Type", "application/json");

  int codigoHTTP = https.POST(cuerpo);

  if (codigoHTTP == 200) {
    Serial.println("Evento guardado correctamente en Firebase");
    https.end();
    return true;
  }

  Serial.printf("Error al guardar evento: %d\n", codigoHTTP);
  Serial.println(https.getString());

  https.end();
  return false;
}

// ---- Enviar Ubicacion
void enviarUbicacionFirebase() {

  if (WiFi.status() != WL_CONNECTED ||
      !firebaseAutenticado ||
      !gps.location.isValid() ||
      !gps.location.isUpdated()) {
    return;
  }

  WiFiClientSecure cliente;
  cliente.useBuiltinCACertBundle();

  HTTPClient https;

  String url = String(FIREBASE_DATABASE_URL);
  url += "/dispositivos/ESP32_001/ubicacion.json?auth=";
  url += idToken;

  if (!https.begin(cliente, url)) {
    Serial.println("No se pudo iniciar HTTPS para GPS");
    return;
  }

  JsonDocument datos;

  datos["latitud"] = gps.location.lat();
  datos["longitud"] = gps.location.lng();
  datos["satelites"] = gps.satellites.value();
  datos["valida"] = true;
  datos["actualizado"][".sv"] = "timestamp";

  String cuerpo;
  serializeJson(datos, cuerpo);

  https.addHeader("Content-Type", "application/json");

  int codigoHTTP = https.PUT(cuerpo);

  if (codigoHTTP == 200) {
    Serial.println("Ubicacion enviada correctamente a Firebase");
  } else {
    Serial.printf("Error al enviar ubicacion: %d\n", codigoHTTP);
    Serial.println(https.getString());
  }

  https.end();
}

// ---- GET ----
String firebaseGET(const String& ruta) {
  WiFiClientSecure cliente;
  cliente.useBuiltinCACertBundle();
  HTTPClient https;
  String url = String(FIREBASE_DATABASE_URL) + ruta + ".json?auth=" + idToken;
  String respuesta = "";
  if (https.begin(cliente, url)) {
    if (https.GET() == 200) respuesta = https.getString();
    https.end();
  }
  return respuesta;
}

void leerConfiguracionFirebase() {
  String res = firebaseGET("/dispositivos/ESP32_001/configuracion");
  if (res.length() > 4) {  // "null" = aún no hay configuración
    JsonDocument doc;
    if (!deserializeJson(doc, res)) {
      distanciaAlerta = doc["distancia_cm"] | 50.0f;
      vibracionActiva = doc["vibracion"] | true;
    }
  }

  if (firebaseGET("/dispositivos/ESP32_001/comandos/localizar") == "true") {
    localizarPendiente = true;
    // Borrar el comando para que no se repita
    WiFiClientSecure cliente;
    cliente.useBuiltinCACertBundle();
    HTTPClient https;
    String url = String(FIREBASE_DATABASE_URL) + "/dispositivos/ESP32_001/comandos/localizar.json?auth=" + idToken;
    if (https.begin(cliente, url)) {
      https.addHeader("Content-Type", "application/json");
      https.PUT("false");
      https.end();
    }
  }
}

// ---- Actualizar la cola de datos
void actualizarColaFirebase() {

  DatosSensores datos;

  datos.distancia1 = d1;
  datos.distancia2 = d2;
  datos.obstaculo1 = obst1;
  datos.obstaculo2 = obst2;

  xQueueOverwrite(colaFirebase, &datos);
}

// ---- Tareas de firebase
void tareaFirebaseFuncion(void *parameter) {

  DatosSensores datosRecibidos;
  HistorialEvento eventoRecibido;

  while (true) {

    if (WiFi.status() == WL_CONNECTED) {
      if (!firebaseAutenticado && (ultimoIntentoFirebase == 0 || millis() - ultimoIntentoFirebase >= 10000)) {
        ultimoIntentoFirebase = millis();
        Serial.println("Intentando iniciar sesion en Firebase...");
        iniciarSesionFirebase();
      }

      if (firebaseAutenticado && millis() - ultimaLecturaConfig >= 3000) {
  ultimaLecturaConfig = millis();
  leerConfiguracionFirebase();
}

      if (firebaseAutenticado && (long)(millis() - tiempoExpiracionToken) >= 0) {

        renovarTokenFirebase();
      }

      if (firebaseAutenticado && xQueueReceive(colaFirebase, &datosRecibidos, pdMS_TO_TICKS(1000)) == pdTRUE) {

        enviarDatosFirebase(
          datosRecibidos.distancia1,
          datosRecibidos.distancia2,
          datosRecibidos.obstaculo1,
          datosRecibidos.obstaculo2
        );
        Serial.println("Datos recibidos de la cola y enviados a la funcion Firebase");
      }
      if (firebaseAutenticado) {
  enviarUbicacionFirebase();
}
      if (firebaseAutenticado && xQueuePeek(colaHistorial, &eventoRecibido, 0) == pdTRUE) {

  if (enviarEventoFirebase(eventoRecibido)) {

    xQueueReceive(colaHistorial, &eventoRecibido, 0);

  }
}

    } else {

      vTaskDelay(pdMS_TO_TICKS(500));
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// ---- historial de eventos ----
void registrarEvento(int sensor, float distancia) {

  HistorialEvento evento;

  evento.sensor = sensor;
  evento.distancia = distancia;
  evento.tiempo = millis();

  if (xQueueSend(colaHistorial, &evento, 0) == pdTRUE) {

    Serial.println("Evento registrado:");
    Serial.printf("Sensor: %d\n", evento.sensor);
    Serial.printf("Distancia: %.1f cm\n", evento.distancia);
    Serial.printf("Tiempo: %lu ms\n", evento.tiempo);

  } else {
    Serial.println("Historial lleno: no se pudo registrar el evento");

  }
}

void diagnosticoWiFi() {
  int n = WiFi.scanNetworks();
  Serial.printf("Redes encontradas: %d\n", n);
  for (int i = 0; i < n; i++) {
    Serial.printf("  %s (%d dBm)\n", WiFi.SSID(i).c_str(), WiFi.RSSI(i));
  }
}

void setup() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  Serial.begin(115200);
  // cola para comunicar las tareas
  colaFirebase = xQueueCreate(1, sizeof(DatosSensores));

  colaHistorial = xQueueCreate(10, sizeof(HistorialEvento));

  if (colaFirebase == NULL || colaHistorial == NULL) {
    Serial.println("Error al crear las colas de Firebase");
  } else {
    Serial.println("Colas de Firebase creadas correctamente");
  }

  Serial2.setRxBufferSize(1024);
  Serial2.begin(9600, SERIAL_8N1, GPS_RX, GPS_TX);

  pinMode(TRIG1, OUTPUT); 
  pinMode(ECHO1, INPUT);
  pinMode(TRIG2, OUTPUT); 
  pinMode(ECHO2, INPUT);
  pinMode(MOTORI, OUTPUT);
  pinMode(MOTORD, OUTPUT);
  pinMode(LED1, OUTPUT); 
  pinMode(LED2, OUTPUT); 
  pinMode(LED3, OUTPUT);

  digitalWrite(LED1, HIGH);                          
  digitalWrite(MOTORI, LOW);
  digitalWrite(MOTORD, LOW);

  diagnosticoWiFi();
  conectarWiFi();
  // Crear tarea de Firebase
  BaseType_t resultado = xTaskCreatePinnedToCore(
    tareaFirebaseFuncion,  
    "TareaFirebase",       
    16384,                 
    NULL,                  
    1,                     
    &tareaFirebase,        
    0                      
  );

  if (resultado == pdPASS) {
    Serial.println("Tarea Firebase creada correctamente");
  } else {
    Serial.println("Error al crear tarea Firebase");
  }
}

void loop() {

  if (WiFi.status() != WL_CONNECTED && millis() - ultimoIntentoWiFi > 10000) {
  Serial.printf("WiFi estado: %d\n", WiFi.status());
  WiFi.disconnect();
  conectarWiFi();
}

static bool conectadoAnteriormente = false;

// ---- Si se conecta correctamente al wifi
if (WiFi.status() == WL_CONNECTED && !conectadoAnteriormente) {

  Serial.println("WiFi conectado correctamente");
  Serial.print("Direccion IP: ");
  Serial.println(WiFi.localIP());

  conectadoAnteriormente = true;
}

// ---- Si se pierde la conexion ----
if (WiFi.status() != WL_CONNECTED && conectadoAnteriormente) {

  Serial.println("Se perdio la conexion WiFi");

  conectadoAnteriormente = false;
}

  leerGPS();
  d1 = medirDistancia(TRIG1, ECHO1);
  delay(30);
  d2 = medirDistancia(TRIG2, ECHO2);

  obst1 = hayObstaculo(d1);
  obst2 = hayObstaculo(d2);

  static bool obst1Anterior = false;
  static bool obst2Anterior = false;

  // Detectar un nuevo obstáculo en el sensor 1
  if (obst1 && !obst1Anterior) {
    registrarEvento(1, d1);
  }

  // Detectar un nuevo obstáculo en el sensor 2
  if (obst2 && !obst2Anterior) {
    registrarEvento(2, d2);
  }

// Actualizar los estados anteriores
obst1Anterior = obst1;
obst2Anterior = obst2;
  
  digitalWrite(MOTORI, (obst1 && vibracionActiva) ? HIGH : LOW);
  digitalWrite(MOTORD, (obst2 && vibracionActiva) ? HIGH : LOW);

  if (localizarPendiente) {
    localizarPendiente = false;
    for (int i = 0; i < 3; i++) {
      digitalWrite(MOTORI, HIGH); digitalWrite(MOTORD, HIGH);
      delay(300);
      digitalWrite(MOTORI, LOW);  digitalWrite(MOTORD, LOW);
      delay(200);
    }
  }
  
  // LEDs de estado
  bool hayInternet = (WiFi.status() == WL_CONNECTED);
  digitalWrite(LED2, hayInternet);
  digitalWrite(LED3, hayInternet && firebaseAutenticado && baseDatosOk);

  // Reporte cada 2 segundos
  if (millis() - ultimoReporteGPS > 2000) {
    ultimoReporteGPS = millis();
    Serial.printf("Sensor 1: %.1f cm | Sensor 2: %.1f cm\n", d1, d2);

    // Actualizar informacion para Firebase
    actualizarColaFirebase();

    if (gps.location.isValid()) {
      Serial.printf("GPS: %.6f, %.6f | Satélites: %d\n",
                    gps.location.lat(), gps.location.lng(), gps.satellites.value());
    } else if (gps.charsProcessed() < 10) {
      Serial.println("GPS: no llegan datos");
    } else {
      Serial.printf("GPS: buscando satélites... (%d)\n", gps.satellites.value());
    }

    //Enviar datos a firebase con funcion enviarDatosFirebase(d1,d2,obst1,obst2)
  }
  delay(60);
}