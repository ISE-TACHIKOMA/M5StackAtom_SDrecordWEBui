#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <WebSocketsServer.h>
#include <SPI.h>
#include <SD.h>
#include <esp_wifi.h>
#include <sys/time.h>
#include <time.h>

static uint64_t epochMsOr0() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  time_t sec = time(nullptr);
  if (sec < 100000) return 0ULL; // 1970年から十分進んでいない=未同期判定
  return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)tv.tv_usec / 1000ULL;
}

// ====================== 設定 ======================
const char* AP_SSID = "ATOM-AP";
const char* AP_PASS = "";                     // オープンAP（CNA出やすい）
const byte   DNS_PORT = 53;
IPAddress apIP(192,168,4,1);
IPAddress netMsk(255,255,255,0);

const int SD_CS = 22;                         // microSD: CS=GPIO22
// ESP32 HW-SPIピン: SCK=18, MISO=19, MOSI=23

// ADC
const int  ADC_PIN = 32;                      // 実機に合わせて 32/33/36/39 等
const bool ADC_TO_VOLT = true;                // true: [V]で表示/記録, false: raw
const uint32_t SAMPLE_INTERVAL_MS = 50;       // 20Hz

// ログ保存
const char* LOG_DIR = "/logs";
const size_t PREVIEW_MAX_LINES = 200;         // プレビューで返す行数（末尾）
const size_t TAIL_MAX_BYTES     = 4096;       // 末尾から読む最大バイト
// =================================================

// サーバ
DNSServer        dnsServer;
WebServer        http(80);
WebSocketsServer ws(81);

// 状態
File    logFile;
bool    isLogging = false;
String  currentFilename = "";
uint32_t lastSend = 0;
uint32_t sessionStartMs = 0;

// ---------- HTML（UI全部入り） ----------
const char HTML_INDEX[] PROGMEM = R"HTML(
<!doctype html>
<html lang="ja">
<head>
<meta charset="utf-8"/>
<meta name="viewport" content="width=device-width,initial-scale=1"/>
<title>ATOM Logger</title>
<style>
  :root{--bg:#0b0f14;--fg:#e6edf3;--mut:#9ca3af;--line:#1f2937;--acc:#7ee787}
  html,body{margin:0;padding:0;background:var(--bg);color:var(--fg);font-family:system-ui,-apple-system,Segoe UI,Roboto,Helvetica,Arial}
  header{padding:12px 16px;background:#111826;border-bottom:1px solid var(--line);position:sticky;top:0}
  h1{margin:0;font-size:18px}
  main{padding:12px 16px;display:grid;gap:16px}
  .card{border:1px solid var(--line);border-radius:12px;padding:12px}
  label{font-size:12px;color:var(--mut)}
  input,select,button{border:1px solid var(--line);background:#0f1621;color:var(--fg);padding:8px 10px;border-radius:10px;font-size:14px}
  button{cursor:pointer}
  .row{display:flex;gap:12px;flex-wrap:wrap;align-items:center}
  .grow{flex:1}
  canvas{display:block;width:100%;height:220px;background:#0b0f14;border:1px solid var(--line);border-radius:8px}
  #val{font:600 22px/1.2 monospace;color:var(--acc)}
  #log{width:100%;height:160px;white-space:pre-wrap}
  table{width:100%;border-collapse:collapse}
  th,td{padding:6px 8px;border-bottom:1px solid var(--line);font-size:14px}
  a{color:#6ea8fe;text-decoration:none}
  small{color:var(--mut)}
</style>
</head>
<body>
<header><h1>ATOM ADC Logger</h1></header>
<main>
  <section class="card">
    <div class="row">
      <div class="grow">
        <label>ファイル名（拡張子省略可・英数-_）：</label>
        <input id="fname" placeholder="session_001.csv" class="grow"/>
      </div>
      <div>
        <button id="startBtn">観測スタート</button>
        <button id="stopBtn" disabled>観測終了</button>
      </div>
    </div>
    <div class="row" style="margin-top:8px">
      <div>Latest:</div><div id="val">--</div><small id="unit">raw</small>
    </div>
    <canvas id="c" width="800" height="220"></canvas>
    <small>WebSocket: <span id="wsStatus">connecting...</span></small>
  </section>

  <section class="card">
    <div class="row">
      <h3 style="margin:0">保存済みファイル</h3>
      <button id="refreshBtn">更新</button>
    </div>
    <div id="files"></div>
  </section>

  <section class="card">
    <div class="row">
      <h3 style="margin:0">プレビュー</h3>
      <select id="sel"></select>
      <button id="prevBtn">末尾プレビュー</button>
      <a id="dlLink" href="#" download>CSVダウンロード</a>
      <button id="delBtn" style="margin-left:auto">選択ファイル削除</button>  <!-- ★追加 -->
    </div>
    <pre id="preview" class="card" style="background:#0b0f14;overflow:auto;max-height:260px"></pre>
  </section>


  <section class="card">
    <h3 style="margin:0 0 8px 0">ログ</h3>
    <textarea id="log" readonly></textarea>
  </section>
</main>

<script>
(function(){
  const canvas = document.getElementById('c');
  const ctx = canvas.getContext('2d');
  const valEl = document.getElementById('val');
  const unitEl= document.getElementById('unit');
  const wsStatus = document.getElementById('wsStatus');
  const fname = document.getElementById('fname');
  const startBtn = document.getElementById('startBtn');
  const stopBtn  = document.getElementById('stopBtn');
  const filesDiv = document.getElementById('files');
  const sel = document.getElementById('sel');
  const prevBtn = document.getElementById('prevBtn');
  const preview = document.getElementById('preview');
  const dlLink = document.getElementById('dlLink');
  const refreshBtn = document.getElementById('refreshBtn');
  const logArea = document.getElementById('log');
  const delBtn = document.getElementById('delBtn');

  function log(s){
    const d  = new Date();
    const ds = d.toLocaleDateString('ja-JP');                              // 2025/2/10
    const ts = d.toLocaleTimeString('ja-JP', {hour12:false});              // 14:23:51
    logArea.value += (logArea.value ? "\n" : "") + `[${ds} ${ts}] ${s}`;   // ← YYYY/MM/DD HH:MM:SS
    logArea.scrollTop = logArea.scrollHeight;
  }
  const maxPts = 400;
  const data = [];
  let vmin=0, vmax=4095, unit="raw";

  function draw(){
    ctx.clearRect(0,0,canvas.width,canvas.height);
    ctx.globalAlpha=0.2; ctx.strokeStyle='#9ca3af'; ctx.beginPath();
    for(let i=0;i<=4;i++){ let y=i*(canvas.height/4); ctx.moveTo(0,y); ctx.lineTo(canvas.width,y); }
    ctx.stroke(); ctx.globalAlpha=1;
    if(data.length<2) return;
    const ymin=vmin, ymax=vmax;
    const dx = canvas.width/Math.max(1,(maxPts-1));
    ctx.strokeStyle='#7ee787'; ctx.beginPath();
    for(let i=0;i<data.length;i++){
      const x=i*dx;
      const norm=(data[i]-ymin)/(ymax-ymin);
      const y=canvas.height - Math.min(Math.max(norm,0),1)*canvas.height;
      if(i===0) ctx.moveTo(x,y); else ctx.lineTo(x,y);
    }
    ctx.stroke();
  }
  function push(v){ if(data.length>=maxPts) data.shift(); data.push(v); draw(); }

  function connectWS(){
    const proto = location.protocol === 'https:' ? 'wss' : 'ws';
    const ws = new WebSocket(proto+'://'+location.hostname+':81/');
    wsStatus.textContent='connecting...';
    ws.onopen=()=>{ wsStatus.textContent='connected'; };
    ws.onclose=()=>{ wsStatus.textContent='disconnected, retry...'; setTimeout(connectWS,1000); };
    ws.onerror=()=>{ wsStatus.textContent='error'; };
    ws.onmessage=(ev)=>{
      try{
        const o=JSON.parse(ev.data); // {raw,volt,vmin,vmax,unit}
        vmin=o.vmin; vmax=o.vmax; unit=o.unit;
        const latest = (unit==='V') ? o.volt.toFixed(3) : o.raw.toFixed(0);
        valEl.textContent = latest; unitEl.textContent = unit;
        push(unit==='V' ? o.volt : o.raw);
      }catch(e){}
    };
  }
  connectWS();

  async function api(path){
    const r = await fetch(path);
    if(!r.ok) throw new Error(await r.text());
    return r.json();
  }
  async function listFiles(){
    try{
      const arr = await api('/api/list');
      sel.innerHTML=''; filesDiv.innerHTML='';
      arr.forEach(f=>{
        const opt=document.createElement('option'); opt.value=f.name; opt.textContent=`${f.name} (${f.size}B)`;
        sel.appendChild(opt);
      });
      if(arr.length===0){ filesDiv.innerHTML='<small>ファイルなし</small>'; }
      else{
        const tbl=['<table><tr><th>名前</th><th>サイズ</th><th>DL</th></tr>'];
        arr.forEach(f=>{
          tbl.push(`<tr><td>${f.name}</td><td>${f.size}</td><td><a href="/download?name=${encodeURIComponent(f.name)}">download</a></td></tr>`);
        });
        tbl.push('</table>'); filesDiv.innerHTML=tbl.join('');
      }
      log('ファイル一覧を取得しました');
    }catch(e){ log('list error: '+e.message); }
  }
  refreshBtn.onclick = listFiles;

  startBtn.onclick = async ()=>{
    let name = (fname.value||'').trim();
    if(!name) { alert('ファイル名を入力してください'); return; }
    // 拡張子補完
    if(!/\.(csv|txt)$/i.test(name)) name += '.csv';
    // 制限（英数 - _ . のみ）
    if(!/^[a-zA-Z0-9_\-\.]+$/.test(name)){ alert('ファイル名は英数・-・_・. のみ'); return; }
    try{
      const r = await api('/api/start?name='+encodeURIComponent(name));
      log('START: '+r.msg);
      startBtn.disabled = true; stopBtn.disabled = false;
    }catch(e){ log('start error: '+e.message); }
    await listFiles();
  };

  stopBtn.onclick = async ()=>{
    try{
      const r = await api('/api/stop');
      log('STOP: '+r.msg);
      startBtn.disabled = false; stopBtn.disabled = true;
    }catch(e){ log('stop error: '+e.message); }
    await listFiles();
  };

  prevBtn.onclick = async ()=>{
    const name = sel.value;
    if(!name){ alert('プレビューするファイルを選択'); return; }
    try{
      const r = await fetch('/api/preview?name='+encodeURIComponent(name));
      if(!r.ok) throw new Error(await r.text());
      const txt = await r.text();
      preview.textContent = txt;
      dlLink.href = 'http://' + location.hostname + '/download?name='+encodeURIComponent(name);
      dlLink.setAttribute('download', name);
      log('プレビュー更新: '+name);
    }catch(e){ log('preview error: '+e.message); }
  };
  delBtn.onclick = async () => {
    const name = sel.value;
    if(!name){ alert('削除するファイルを選択'); return; }
    if(!confirm(`本当に削除しますか？\n${name}`)) return;
    try{
      const r = await fetch('/api/delete?name='+encodeURIComponent(name));
      if(!r.ok) throw new Error(await r.text());
      const res = await r.json();
      log('DELETE: '+(res.msg || name));
      // 表示を更新
      preview.textContent = '';
      await listFiles();
    }catch(e){ log('delete error: '+e.message); }
  };

  // 初期化
  listFiles();
})();
</script>
</body>
</html>
)HTML";

// ---------- ユーティリティ ----------
void send302ToRoot() {
  http.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
  http.sendHeader("Pragma", "no-cache");
  http.sendHeader("Location", String("http://") + apIP.toString() + "/");
  http.send(302, "text/plain", "Redirecting");
}
bool isCaptivePortal() {
  if (!http.hostHeader().equals(apIP.toString())) { send302ToRoot(); return true; }
  return false;
}
String sanitizeName(const String& in){
  String s; s.reserve(in.length());
  for (size_t i=0;i<in.length();++i){
    char c=in[i];
    if (isalnum((unsigned char)c) || c=='_' || c=='-' || c=='.') s+=c;
  }
  return s;
}
String pathFromName(const String& name){
  String p = LOG_DIR;
  if (p.endsWith("/")==false) p+="/";
  p += name;
  return p;
}

// ---------- SD補助 ----------
bool ensureLogDir(){
  if (SD.exists(LOG_DIR)) return true;
  return SD.mkdir(LOG_DIR);
}

// 末尾から最大TAIL_MAX_BYTES読み、最後の PREVIEW_MAX_LINES 行を返す（テキスト）
String tailFile(const String& filepath){
  File f = SD.open(filepath, FILE_READ);
  if (!f) return "open failed";
  uint64_t size = f.size();
  size_t readBytes = (size < TAIL_MAX_BYTES) ? size : TAIL_MAX_BYTES;
  f.seek(size - readBytes);
  String chunk; chunk.reserve(readBytes+1);
  while (f.available()){
    int c=f.read();
    if (c<0) break;
    chunk += (char)c;
  }
  f.close();
  // 行に分割
  int linesCount=0;
  for(int i=chunk.length()-1;i>=0;i--) if (chunk[i]=='\n') { linesCount++; if (linesCount> (int)PREVIEW_MAX_LINES) { chunk.remove(0, i+1); break; } }
  return chunk;
}

// ---------- ハンドラ（HTTP） ----------
void handleRoot(){
  if (isCaptivePortal()) return;
  http.send_P(200, "text/html; charset=utf-8", HTML_INDEX);
}
void handleNotFound(){ if (isCaptivePortal()) return; send302ToRoot(); }

// OS接続チェック（常時302）
// void handle_generate_204()               { send302ToRoot(); }
// void handle_android_gen_204()            { send302ToRoot(); }
// void handle_android_connectivity()       { send302ToRoot(); }
// void handle_apple_hotspot()              { send302ToRoot(); }
// void handle_apple_success()              { send302ToRoot(); }
// void handle_win_ncsi_txt()               { send302ToRoot(); }
// void handle_win_connecttest()            { send302ToRoot(); }
// void handle_kindle_stub()                { send302ToRoot(); }
// --- OSの接続判定用: ここは絶対にリダイレクトさせない ---
// Android
void handle_generate_204()               { http.send(204); }  // /generate_204
void handle_android_gen_204()            { http.send(204); }  // /gen_204
void handle_android_connectivity()       { http.send(204); }  // /connectivitycheck/generate_204
// Apple (iOS/macOS)
void handle_apple_hotspot()              { http.send(200, "text/html", "Success"); } // /hotspot-detect.html
void handle_apple_success()              { http.send(200, "text/plain", "Success"); } // /success.html, /success.txt
// Windows
void handle_win_ncsi_txt()               { http.send(200, "text/plain", "Microsoft NCSI"); } // /ncsi.txt
void handle_win_connecttest()            { http.send(200, "text/plain", "Microsoft Connect Test"); } // /connecttest.txt
// Kindleなど
void handle_kindle_stub()                { http.send(204); }  // /kindle-wifi/wifistub.html


// 追加：パスからファイル名だけを取り出す
static String baseNameFromPath(const String& p) {
  int slash = p.lastIndexOf('/');
  return (slash >= 0) ? p.substring(slash + 1) : p;
}

// 置き換え：/api/list ハンドラ
void handle_api_list(){
  File dir = SD.open(LOG_DIR);
  String out = "[";
  bool first = true;
  if (dir){
    File f;
    while ((f = dir.openNextFile())) {
      if (!f.isDirectory()){
        String full = String(f.name());           // 例: "/logs/20251023_01.csv" など
        String base = baseNameFromPath(full);     // → "20251023_01.csv"
        if (!first) out += ",";
        first = false;
        out += "{\"name\":\"" + base + "\",\"size\":" + String((unsigned long)f.size()) + "}";
      }
      f.close();
    }
    dir.close();
  }
  out += "]";
  http.send(200, "application/json; charset=utf-8", out);
}

// /api/start?name=xxx.csv
void handle_api_start(){
  if (isLogging){ http.send(400,"application/json","{\"err\":\"already logging\"}"); return; }
  if (!http.hasArg("name")) { http.send(400,"application/json","{\"err\":\"name required\"}"); return; }
  String name = sanitizeName(http.arg("name"));
  if (!name.length()){ http.send(400,"application/json","{\"err\":\"bad name\"}"); return; }
  if (!name.endsWith(".csv") && !name.endsWith(".txt")) name += ".csv";
  if (!ensureLogDir()) { http.send(500,"application/json","{\"err\":\"mkdir failed\"}"); return; }

  String path = pathFromName(name);
  logFile = SD.open(path, FILE_APPEND);
  if (!logFile){ http.send(500,"application/json","{\"err\":\"open failed\"}"); return; }

  // ヘッダ（存在しない/空なら書く）
  if (logFile.size() == 0){
    logFile.print("epoch_ms,ms_since_start,raw,volt\r\n");
  }

  isLogging = true;
  currentFilename = name;
  sessionStartMs = millis();
  String msg = String("{\"ok\":true,\"msg\":\"logging to ") + name + "\"}";
  http.send(200, "application/json; charset=utf-8", msg);
}

// /api/stop
void handle_api_stop(){
  if (!isLogging){ http.send(400,"application/json","{\"err\":\"not logging\"}"); return; }
  isLogging=false;
  if (logFile) { logFile.flush(); logFile.close(); }
  String msg = String("{\"ok\":true,\"msg\":\"stopped file=") + currentFilename + "\"}";
  http.send(200, "application/json; charset=utf-8", msg);
  currentFilename="";
}

// /api/preview?name=xxx.csv  → テキスト（末尾PREVIEW_MAX_LINES）
void handle_api_preview(){
  if (!http.hasArg("name")) { http.send(400,"text/plain","name required"); return; }
  String name = sanitizeName(http.arg("name"));
  String path = pathFromName(name);
  if (!SD.exists(path)){ http.send(404,"text/plain","not found"); return; }
  String txt = tailFile(path);
  http.send(200, "text/plain; charset=utf-8", txt);
}

// /download?name=xxx.csv → ダウンロード
void handle_download(){
  if (!http.hasArg("name")) { http.send(400,"text/plain","name required"); return; }
  String name = sanitizeName(http.arg("name"));
  String path = pathFromName(name);
  if (!SD.exists(path)){ http.send(404,"text/plain","not found"); return; }

  File f = SD.open(path, FILE_READ);
  if (!f){ http.send(500,"text/plain","open failed"); return; }

  // Content-Length 付きで安定配信
  http.sendHeader("Content-Disposition","attachment; filename=\"" + name + "\"");
  http.sendHeader("Connection","close");
  http.streamFile(f, "text/csv");   // => 自動で Content-Length を付与して送ってくれる
  f.close();
}


// ---------- WebSocket ----------
void onWsEvent(uint8_t num, WStype_t type, uint8_t * payload, size_t len){
  (void)num; (void)type; (void)payload; (void)len;
}

// ---------- 送信＆記録 ----------
void sendAndMaybeLog(){
  int raw = analogRead(ADC_PIN);
  float volt = (float)raw * (3.3f / 4095.0f); // 概算（要キャリブ補正可）

  // WS配信
  String json = "{";
  json += "\"raw\":"  + String(raw);
  json += ",\"volt\":"+ String(volt, 4);
  if (ADC_TO_VOLT) {
    json += ",\"vmin\":0,\"vmax\":3.3,\"unit\":\"V\"";
  } else {
    json += ",\"vmin\":0,\"vmax\":4095,\"unit\":\"raw\"";
  }
  json += "}";
  ws.broadcastTXT(json);

  // ログ記録
  if (isLogging && logFile){
    uint32_t ms = millis() - sessionStartMs;
    uint64_t epoch = epochMsOr0();
    if (ADC_TO_VOLT) {
      logFile.printf("%llu,%lu,%d,%.4f\r\n",
                    (unsigned long long)epoch,
                    (unsigned long)ms, raw, volt);
    } else {
      // rawを2回（仕様維持）。必要があればvolt欄に空欄を書きたければ "" に変更可
      logFile.printf("%llu,%lu,%d,%d\r\n",
                    (unsigned long long)epoch,
                    (unsigned long)ms, raw, raw);
    }
    static uint32_t lastFlush=0;
    if (millis()-lastFlush > 1000){ logFile.flush(); lastFlush=millis(); }
  }
}

void handle_api_delete(){
  if (!http.hasArg("name")) { http.send(400,"application/json","{\"err\":\"name required\"}"); return; }
  String name = sanitizeName(http.arg("name"));
  if (!name.length())      { http.send(400,"application/json","{\"err\":\"bad name\"}"); return; }

  // 現在記録中のファイルは削除させない（安全策）
  if (isLogging && currentFilename == name){
    http.send(409,"application/json","{\"err\":\"currently logging this file; stop first\"}");
    return;
  }

  String path = pathFromName(name);
  if (!SD.exists(path)) { http.send(404,"application/json","{\"err\":\"not found\"}"); return; }

  bool ok = SD.remove(path);
  if (!ok) { http.send(500,"application/json","{\"err\":\"remove failed\"}"); return; }

  http.send(200,"application/json", String("{\"ok\":true,\"msg\":\"deleted ") + name + "\"}");
}


// ====================== setup / loop ======================
void setup() {
  Serial.begin(115200);
  delay(300);

  // Wi-Fi省電力オフ（安定優先）
  esp_wifi_set_ps(WIFI_PS_NONE);

  // ADC
  analogReadResolution(12);
  analogSetPinAttenuation(ADC_PIN, ADC_11db); // ~3.3V相当

  // SPI & SD
  SPI.begin(23, 33, 19, SD_CS);  // SCK=18, MISO=19, MOSI=23, CS=22
  if (!SD.begin(SD_CS)) {
    Serial.println("[SD] mount failed!");
  } else {
    Serial.println("[SD] initialized.");
    ensureLogDir();
  }

  // AP（クリーンに）
  WiFi.persistent(false);
  WiFi.disconnect(true, true);
  delay(200);
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(apIP, apIP, netMsk);
  bool ok = WiFi.softAP(AP_SSID, AP_PASS);
  if (!ok) Serial.println("[WiFi] softAP start failed");

  Serial.println("===== AP INFO =====");
  Serial.print("SSID: "); Serial.println(AP_SSID);
  Serial.print("PASS: "); Serial.println(strlen(AP_PASS)? AP_PASS:"(OPEN)");
  Serial.print("IP  : "); Serial.println(WiFi.softAPIP());
  Serial.print("CH  : "); Serial.println(WiFi.channel());
  Serial.print("MAC : "); Serial.println(WiFi.softAPmacAddress());
  Serial.println("===================");

  // DNS (全ドメイン→AP IP)
  dnsServer.start(DNS_PORT, "*", apIP);

  // HTTPルーティング
  http.on("/", handleRoot);
  http.onNotFound(handleNotFound);

  // CNA用パス
  http.on("/generate_204", HTTP_ANY, handle_generate_204);
  http.on("/gen_204", HTTP_ANY, handle_android_gen_204);
  http.on("/connectivitycheck/generate_204", HTTP_ANY, handle_android_connectivity);
  http.on("/hotspot-detect.html", HTTP_ANY, handle_apple_hotspot);
  http.on("/success.html", HTTP_ANY, handle_apple_success);
  http.on("/success.txt", HTTP_ANY, handle_apple_success);
  http.on("/ncsi.txt", HTTP_ANY, handle_win_ncsi_txt);
  http.on("/connecttest.txt", HTTP_ANY, handle_win_connecttest);
  http.on("/kindle-wifi/wifistub.html", HTTP_ANY, handle_kindle_stub);

  // API
  http.on("/api/list", HTTP_GET, handle_api_list);
  http.on("/api/start", HTTP_GET, handle_api_start);
  http.on("/api/stop",  HTTP_GET, handle_api_stop);
  http.on("/api/preview", HTTP_GET, handle_api_preview);
  http.on("/download", HTTP_GET, handle_download);
  http.on("/api/delete", HTTP_GET, handle_api_delete);      // 単一ファイル削除

  http.begin();

  // WebSocket
  ws.begin();
  ws.onEvent(onWsEvent);
}

void loop() {
  dnsServer.processNextRequest();
  http.handleClient();
  ws.loop();

  uint32_t now = millis();
  if (now - lastSend >= SAMPLE_INTERVAL_MS) {
    lastSend = now;
    sendAndMaybeLog();
  }
}
