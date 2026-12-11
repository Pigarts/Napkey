/*
 * NaoKey para ESP32-S2 Mini (Wemos/LOLIN S2 Mini) - PROTOTIPO, senhas em texto puro!
 *   
 * Arduino IDE:
 *   Placa:            "LOLIN S2 Mini"  (core esp32 da Espressif)
 *   USB CDC On Boot:  Disabled
 *   Partition Scheme: "Default 4MB with spiffs" (padrao)
 *
 * Bibliotecas (Library Manager): Adafruit SSD1306, Adafruit GFX, ArduinoJson (v7)
 * (Wi-Fi, WebServer, USB HID e LittleFS ja vem no core)
 *
 * Ligacoes:
 *   Botao : o botao "0" que ja existe na placa (GPIO0). Nada para ligar.
 *           (se preferir um botao externo: qualquer GPIO 1..21 -> GND e mude BTN_PIN)
 *   OLED  : VCC -> 3V3 | GND -> G | SCL -> GPIO35 | SDA -> GPIO33   (endereco 0x3C)
 *
 * Uso:
 *   - Clique curto (acorda)   : abre a lista
 *   - Cliques curtos          : proxima senha
 *   - Clique longo (>0,7 s)   : digita a senha e volta a dormir
 *   - Segurar ~2 s ao acordar : modo de edicao Wi-Fi. Conecte-se a rede
 *                               NapKey e acesse http://192.168.4.1.
 *                               Gerencie as senhas pelo navegador e aperte o
 *                               botao para sair (ou aguarde 10 minutos).
 *
 * Observacoes:
 *   - O JSON fica guardado em LittleFS (/senhas.json).
 *   - O ponto de acesso e protegido por senha; nao fornece acesso a internet.
 *   - Os dados sao validados antes de salvar; entradas invalidas nao substituem
 *     o arquivo anterior.
 *   - Teclado em layout US. Em ABNT2 alguns simbolos saem diferentes.
 *   - Se cair em loop de upload: segure 0, aperte RST, solte 0 (modo bootloader).
 *   - Ligar a placa (ou apertar RST) com o botao 0 pressionado entra no bootloader.
 *     Para o modo Wi-Fi, acorde da deep sleep segurando o botao.
 */

#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <vector>

#include "USB.h"
#include "USBHIDKeyboard.h"
#include <WiFi.h>
#include <WebServer.h>
#include "driver/rtc_io.h"
#include "esp_sleep.h"

// ---------------------------- Configuracao ----------------------------
#define BTN_PIN 0                // precisa ser RTC GPIO (0..21 no S2)
const uint8_t  PIN_SDA   = 33;
const uint8_t  PIN_SCL   = 35;
const uint8_t  OLED_ADDR = 0x3C;

const uint16_t LONG_PRESS_MS   = 700;     // toque longo (digitar)
const uint16_t XLONG_PRESS_MS  = 2000;    // toque extra longo no boot (Wi-Fi)
const uint32_t IDLE_TIMEOUT_MS = 15000;   // sem interacao -> dormir
const uint32_t WEB_TIMEOUT_MS  = 600000;  // modo Wi-Fi: maximo 10 min
const uint32_t USB_ENUM_MS     = 2500;    // tempo minimo p/ o PC reconhecer o teclado
const bool     PRESS_ENTER_AFTER = false; // apertar Enter depois da senha?
const char*    JSON_PATH = "/senhas.json";

// ------------------------------ Objetos -------------------------------
Adafruit_SSD1306 display(128, 64, &Wire, -1);
USBHIDKeyboard Keyboard;
WebServer server(80);

struct Entry {
  String name;
  String value;
};
std::vector<Entry> entries;

bool displayOk = false;
bool fsOk = false;
uint32_t usbStartMs = 0;
String loadError = "";

const char* AP_SSID = "NapKey";
const char* AP_PASSWORD = "picopass"; // minimo 8 caracteres

// ------------------------------- Botao --------------------------------
bool btnDown() { return digitalRead(BTN_PIN) == LOW; }

void waitRelease() {
  while (btnDown()) delay(5);
  delay(30);
}

// Codigos de retorno do botao (macros evitam problema de prototipos automaticos do Arduino)
#define P_NONE  0
#define P_SHORT 1
#define P_LONG  2

void drawPressProgress(uint8_t percent);

uint8_t readPress(uint32_t timeoutMs) {
  uint32_t t0 = millis();
  while (!btnDown()) {
    if (millis() - t0 > timeoutMs) return P_NONE;
    delay(5);
  }
  delay(20);  // debounce
  uint32_t p0 = millis();
  while (btnDown()) {
    uint32_t heldMs = millis() - p0;
    uint8_t percent = (heldMs >= LONG_PRESS_MS) ? 100 :
                      (uint8_t)((heldMs * 100UL) / LONG_PRESS_MS);
    drawPressProgress(percent);
    if (heldMs >= LONG_PRESS_MS) {
      waitRelease();
      return P_LONG;
    }
    delay(15);
  }
  drawPressProgress(0);
  delay(20);
  return P_SHORT;
}

// ------------------------------- Display ------------------------------
void showMessage(const String &l1, const String &l2 = "", const String &l3 = "") {
  if (!displayOk) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  // Mensagem principal em fonte maior, centralizada.
  display.setTextSize(2);
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(l1, 0, 0, &x1, &y1, &w, &h);
  if (w > 128) {
    display.setTextSize(1);
    display.getTextBounds(l1, 0, 0, &x1, &y1, &w, &h);
  }
  int x = (128 - (int)w) / 2;
  display.setCursor(max(0, x), 8);
  display.print(l1);

  // Linhas auxiliares menores para manter legibilidade sem cortar texto.
  display.setTextSize(1);
  if (l2.length()) {
    display.getTextBounds(l2, 0, 0, &x1, &y1, &w, &h);
    display.setCursor(max(0, (128 - (int)w) / 2), 36);
    display.print(l2);
  }
  if (l3.length()) {
    display.getTextBounds(l3, 0, 0, &x1, &y1, &w, &h);
    display.setCursor(max(0, (128 - (int)w) / 2), 49);
    display.print(l3);
  }
  display.display();
}

int oledSelectedIndex = 0;

void drawSelectedEntry(int idx, uint8_t progress) {
  if (!displayOk) return;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  // Header: position in the ordered list.
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("NapKey");
  display.setCursor(91, 0);
  display.print(idx + 1);
  display.print("/");
  display.print(entries.size());
  display.drawFastHLine(0, 11, 128, SSD1306_WHITE);

  // Large, centered credential name. Two lines are available.
  String name = entries[idx].name;
  name.trim();
  display.setTextSize(2);

  if (name.length() <= 10) {
    int16_t x1, y1;
    uint16_t w, h;
    display.getTextBounds(name, 0, 0, &x1, &y1, &w, &h);
    int x = (128 - (int)w) / 2;
    display.setCursor(max(0, x), 25);
    display.print(name);
  } else {
    int splitAt = name.lastIndexOf(' ', 10);
    if (splitAt < 1) splitAt = 10;
    String line1 = name.substring(0, splitAt);
    String line2 = name.substring(splitAt);
    line2.trim();
    if (line2.length() > 10) line2 = line2.substring(0, 10);
    int16_t x1, y1;
    uint16_t w, h;
    display.getTextBounds(line1, 0, 0, &x1, &y1, &w, &h);
    display.setCursor(max(0, (128 - (int)w) / 2), 18);
    display.print(line1);
    display.getTextBounds(line2, 0, 0, &x1, &y1, &w, &h);
    display.setCursor(max(0, (128 - (int)w) / 2), 38);
    display.print(line2);
  }

  // Long-press progress bar at the bottom edge.
  display.drawRect(1, 48, 126, 10, SSD1306_WHITE);
  if (progress > 0) {
    int fillWidth = (124 * min((int)progress, 100)) / 100;
    if (fillWidth > 0) display.fillRect(2, 49, fillWidth, 7, SSD1306_WHITE);
  }
  display.display();
}

void drawPressProgress(uint8_t percent) {
  if (!displayOk || entries.empty()) return;
  static int lastPercent = -1;
  // Redraw only when the displayed percentage changes.
  if (percent == 0) lastPercent = -1;
  if ((int)percent == lastPercent) return;
  lastPercent = percent;
  drawSelectedEntry(oledSelectedIndex, percent);
}

// ------------------------------ Deep sleep ----------------------------
void goSleep() {
  showMessage("Dormindo...");
  delay(300);
  waitRelease();  // wake = nivel baixo, entao so dorme com o botao solto
  if (displayOk) display.ssd1306_command(SSD1306_DISPLAYOFF);
  delay(20);

  rtc_gpio_pullup_en((gpio_num_t)BTN_PIN);
  rtc_gpio_pulldown_dis((gpio_num_t)BTN_PIN);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)BTN_PIN, 0);
  esp_deep_sleep_start();
}

// ------------------------------ Armazenamento -------------------------
const char *DEFAULT_JSON =
  "[\n"
  "  {\"display_name\": \"Exemplo\", \"value\": \"troque-esta-senha\"}\n"
  "]\n";

String stripBom(const String &s) {
  if (s.length() >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF)
    return s.substring(3);
  return s;
}

String readJsonFile() {
  if (!fsOk) return "";
  if (!LittleFS.exists(JSON_PATH)) {
    File w = LittleFS.open(JSON_PATH, "w");
    if (w) { w.print(DEFAULT_JSON); w.close(); }
  }
  File f = LittleFS.open(JSON_PATH, "r");
  if (!f) return "";
  String s = f.readString();
  f.close();
  return s;
}

bool loadPasswords() {
  entries.clear();
  if (!fsOk) { loadError = "Falha no LittleFS"; return false; }
  String txt = stripBom(readJsonFile());
  if (txt.length() == 0) { loadError = "Arquivo vazio"; return false; }

  JsonDocument doc;
  if (deserializeJson(doc, txt)) { loadError = "JSON invalido"; return false; }

  for (JsonObject o : doc.as<JsonArray>()) {
    const char *name = o["display_name"] | "";
    const char *value = o["value"] | "";
    if (strlen(name) == 0) continue;
    entries.push_back({String(name), String(value)});
  }
  if (entries.empty()) { loadError = "Lista vazia"; return false; }
  return true;
}

// -------------------------- Interface Wi-Fi ---------------------------
static const char WEB_PAGE[] PROGMEM =
"<!doctype html>\n"
"<html lang=\"pt-BR\">\n"
"<head>\n"
"<meta charset=\"utf-8\">\n"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
"<meta name=\"theme-color\" content=\"#111014\">\n"
"<title>NapKey · Gerenciar senhas</title>\n"
"<style>\n"
":root{color-scheme:dark;--bg:#0d0c10;--panel:#17151c;--panel2:#201d26;--line:#302b37;--text:#f7f3f8;--muted:#a49baa;--pink:#ff5ca8;--pink2:#ff8bc1;--danger:#ff647c;--good:#70dfb1}\n"
"*{box-sizing:border-box}body{margin:0;background:radial-gradient(ellipse at 85% -10%,#49213b 0,transparent 38%),var(--bg);color:var(--text);font:15px/1.5 Inter,ui-sans-serif,system-ui,-apple-system,\"Segoe UI\",sans-serif;min-height:100vh}\n"
"button,input{font:inherit}button{cursor:pointer}.shell{width:min(1040px,100%);margin:auto;padding:28px 22px 60px}\n"
"header{display:flex;align-items:center;justify-content:space-between;gap:18px;margin-bottom:34px}\n"
".brand{display:flex;align-items:center;gap:13px}.logo{width:44px;height:44px;border-radius:14px;background:linear-gradient(135deg,#ff5ca8,#a83d86);display:grid;place-items:center;box-shadow:0 8px 28px #ff5ca833;font-size:22px}\n"
"h1{font-size:20px;letter-spacing:-.5px;margin:0}.sub{color:var(--muted);font-size:13px}.connection{display:flex;align-items:center;gap:8px;border:1px solid var(--line);border-radius:999px;padding:8px 12px;color:var(--muted);font-size:12px}.dot{width:7px;height:7px;border-radius:50%;background:var(--good);box-shadow:0 0 12px #70dfb188}\n"
".hero{display:flex;justify-content:space-between;align-items:end;gap:20px;margin-bottom:22px}.eyebrow{color:var(--pink2);font-size:11px;font-weight:800;letter-spacing:2px;text-transform:uppercase}.hero h2{font-size:clamp(27px,5vw,38px);letter-spacing:-1.4px;line-height:1.1;margin:7px 0}.hero p{margin:0;color:var(--muted)}\n"
".actions{display:flex;gap:10px;flex-wrap:wrap}.btn{border:1px solid var(--line);background:var(--panel2);color:var(--text);border-radius:12px;padding:11px 15px;font-weight:650;transition:.18s}.btn:hover{transform:translateY(-1px);border-color:#6c5267}.btn.primary{background:linear-gradient(135deg,#ff5ca8,#d83d91);border:0;color:white;box-shadow:0 7px 22px #ff5ca82b}.btn.danger{color:#ff8799}.btn:disabled{opacity:.5;cursor:wait;transform:none}\n"
".stats{display:grid;grid-template-columns:repeat(3,1fr);gap:12px;margin:24px 0}.stat,.workspace{background:linear-gradient(145deg,#1c1921,#141218);border:1px solid var(--line);border-radius:18px}.stat{padding:15px 17px}.stat strong{display:block;font-size:23px;letter-spacing:-.7px}.stat span{font-size:12px;color:var(--muted)}\n"
".workspace{padding:20px}.toolbar{display:flex;justify-content:space-between;align-items:center;gap:12px;margin-bottom:15px}.toolbar h3{margin:0;font-size:16px}.search{width:min(260px,52%);background:#100e14;border:1px solid var(--line);border-radius:11px;color:var(--text);padding:10px 12px;outline:none}.search:focus,.field input:focus{border-color:var(--pink);box-shadow:0 0 0 3px #ff5ca81a}\n"
".list{display:grid;gap:9px}.item{display:flex;align-items:center;gap:10px;padding:13px;background:#141218;border:1px solid #2b2631;border-radius:14px;min-width:0}.drag-handle{flex:none;width:27px;align-self:stretch;display:grid;place-items:center;padding:0;border:0;background:transparent;color:#827887;font-size:23px;cursor:grab;touch-action:none;user-select:none;-webkit-user-select:none}.drag-handle:active{cursor:grabbing;color:var(--pink2)}.item.dragging{opacity:.42;border-color:var(--pink)}.item.drop-target{border-color:var(--pink);box-shadow:0 0 0 2px #ff5ca822}.avatar{flex:none;width:39px;height:39px;border-radius:12px;background:#382235;color:#ff9aca;display:grid;place-items:center;font-weight:800}.info{min-width:0;flex:1}.name{font-weight:700;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.secret{font-size:12px;color:var(--muted);letter-spacing:1.5px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.item-actions{display:flex;gap:7px}.iconbtn{width:36px;height:36px;border-radius:10px;border:1px solid var(--line);background:#201d26;color:#ddd6e1}.iconbtn:hover{border-color:var(--pink);color:var(--pink2)}.empty{padding:42px 15px;text-align:center;color:var(--muted);border:1px dashed #39313e;border-radius:14px}.empty b{display:block;color:var(--text);margin-bottom:5px}\n"
".footer{display:flex;justify-content:space-between;gap:15px;align-items:center;margin-top:16px;color:var(--muted);font-size:12px}.toast{position:fixed;left:50%;bottom:24px;transform:translate(-50%,20px);opacity:0;pointer-events:none;background:#24202a;border:1px solid #554052;color:white;padding:12px 17px;border-radius:12px;box-shadow:0 12px 35px #0008;transition:.25s;z-index:5}.toast.show{opacity:1;transform:translate(-50%,0)}.toast.error{border-color:#914052}\n"
".generator{margin:16px 0 4px;padding:14px;background:#131117;border:1px solid #39313e;border-radius:14px}.generator-head{display:flex;justify-content:space-between;align-items:center;gap:10px}.generator-head b{display:block;font-size:13px}.generator-head small{display:block;color:var(--muted);font-size:11px}.generator-btn{padding:8px 11px;color:var(--pink2);border-color:#67405a}.checks{display:grid;grid-template-columns:1fr 1fr;gap:11px 8px;margin:16px 0}.check{display:flex;align-items:center;gap:7px;font-size:12px;color:#eee8f0;cursor:pointer}.check input{position:absolute;opacity:0;width:1px;height:1px}.checkmark{width:17px;height:17px;border:1px solid #655967;border-radius:5px;background:#211d26;display:inline-grid;place-items:center;flex:none}.check input:checked+.checkmark{background:var(--pink);border-color:var(--pink)}.check input:checked+.checkmark:after{content:\"✓\";font-size:12px;color:#fff;font-weight:900}.check input:focus-visible+.checkmark{outline:2px solid var(--pink2);outline-offset:2px}.generator-foot{display:flex;align-items:center;gap:8px;color:var(--muted);font-size:11px}.generator-foot label{color:#d9d1dc;font-weight:650}.generator-foot input{flex:1;min-width:50px;accent-color:var(--pink)}.generator-foot b{color:var(--pink2);font-size:12px}.modal-back{position:fixed;inset:0;background:#08070bcc;display:none;place-items:center;padding:18px;z-index:4}.modal-back.open{display:grid}.modal{width:min(440px,100%);background:#1a1720;border:1px solid #403744;border-radius:20px;padding:22px;box-shadow:0 25px 90px #0009}.modal h3{margin:0 0 4px;font-size:20px}.modal p{margin:0 0 20px;color:var(--muted);font-size:13px}.field{display:grid;gap:7px;margin:14px 0}.field label{font-size:12px;color:#c9c0ce;font-weight:700}.field input{width:100%;background:#100e14;border:1px solid var(--line);border-radius:11px;color:white;padding:12px;outline:none}.modal-actions{display:flex;justify-content:flex-end;gap:9px;margin-top:20px}\n"
"@media(max-width:620px){.shell{padding:20px 14px 40px}header{margin-bottom:28px}.connection{font-size:0;padding:10px}.connection .dot{width:9px;height:9px}.hero{display:block}.hero .actions{margin-top:18px}.stats{gap:8px}.stat{padding:12px}.stat strong{font-size:20px}.workspace{padding:13px}.toolbar{align-items:stretch;flex-direction:column}.search{width:100%}.item{gap:9px;padding:10px}.item-actions{gap:5px}.iconbtn{width:33px;height:33px}.footer{align-items:flex-start;flex-direction:column}}\n"
"</style>\n"
"</head>\n"
"<body>\n"
"<div class=\"shell\">\n"
"<header><div class=\"brand\"><div class=\"logo\">✦</div><div><h1>NapKey</h1><div class=\"sub\">Seu cofre de senhas local</div></div></div><div class=\"connection\"><i class=\"dot\"></i> Conectado ao dispositivo</div></header>\n"
"<section class=\"hero\"><div><div class=\"eyebrow\">Painel de gerenciamento</div><h2>Suas senhas,<br>do seu jeito<span style=\"color:var(--pink)\">.</span></h2><p>Adicione, edite e organize suas credenciais.</p></div><div class=\"actions\"><button class=\"btn\" onclick=\"loadData()\">↻ Atualizar</button><button class=\"btn primary\" onclick=\"openEditor()\">＋ Nova senha</button></div></section>\n"
"<section class=\"stats\"><div class=\"stat\"><strong id=\"count\">—</strong><span>Credenciais salvas</span></div><div class=\"stat\"><strong>Local</strong><span>Armazenamento no dispositivo</span></div><div class=\"stat\"><strong>Privado</strong><span>Rede Wi-Fi sem internet</span></div></section>\n"
"<section class=\"workspace\"><div class=\"toolbar\"><h3>Suas credenciais</h3><input class=\"search\" id=\"search\" placeholder=\"Buscar por nome...\" oninput=\"render()\"></div><div class=\"list\" id=\"list\"><div class=\"empty\">Carregando suas senhas…</div></div><div class=\"footer\"><span>As alterações são gravadas na memória do NapKey.</span><span id=\"status\">Sincronizando…</span></div></section>\n"
"</div>\n"
"<div class=\"modal-back\" id=\"modal\"><div class=\"modal\"><h3 id=\"modalTitle\">Nova credencial</h3><p>Preencha os dados que deseja guardar no NapKey.</p><div class=\"field\"><label for=\"entryName\">NOME / SERVIÇO</label><input id=\"entryName\" maxlength=\"48\" placeholder=\"Ex.: E-mail pessoal\"></div><div class=\"field\"><label for=\"entryValue\">SENHA</label><input id=\"entryValue\" maxlength=\"160\" placeholder=\"Digite a senha\" autocomplete=\"off\"></div>\n"
"<div class=\"generator\"><div class=\"generator-head\"><div><b>Gerar senha forte</b><small>Escolha os tipos de caracteres</small></div><button type=\"button\" class=\"btn generator-btn\" onclick=\"generatePassword()\">✦ Gerar senha</button></div>\n"
"<div class=\"checks\">\n"
"<label class=\"check\"><input type=\"checkbox\" id=\"genUpper\" checked><span class=\"checkmark\"></span> Maiúsculas <em>A–Z</em></label>\n"
"<label class=\"check\"><input type=\"checkbox\" id=\"genLower\" checked><span class=\"checkmark\"></span> Minúsculas <em>a–z</em></label>\n"
"<label class=\"check\"><input type=\"checkbox\" id=\"genNumbers\" checked><span class=\"checkmark\"></span> Números <em>0–9</em></label>\n"
"<label class=\"check\"><input type=\"checkbox\" id=\"genSymbols\" checked><span class=\"checkmark\"></span> Símbolos <em>!@#</em></label>\n"
"</div><div class=\"generator-foot\"><label for=\"genLength\">Comprimento</label><input id=\"genLength\" type=\"range\" min=\"8\" max=\"64\" value=\"20\" oninput=\"$('genLengthValue').textContent=this.value\"><b id=\"genLengthValue\">20</b><span>caracteres</span></div></div>\n"
"<div class=\"modal-actions\"><button class=\"btn\" onclick=\"closeEditor()\">Cancelar</button><button class=\"btn primary\" id=\"saveBtn\" onclick=\"saveEntry()\">Salvar credencial</button></div></div></div>\n"
"<div class=\"toast\" id=\"toast\"></div>\n"
"<script>\n"
"let entries=[],editing=-1,visible=new Set();\n"
"const $=id=>document.getElementById(id);\n"
"function toast(msg,error=false){let t=$('toast');t.textContent=msg;t.className='toast show'+(error?' error':'');setTimeout(()=>t.className='toast',2600)}\n"
"async function loadData(){ $('status').textContent='Carregando…';try{let r=await fetch('/api/passwords');if(!r.ok)throw Error('Falha ao carregar');entries=await r.json();render();$('status').textContent='Dados atualizados';}catch(e){$('status').textContent='Sem comunicação';toast(e.message,true)}}\n"
"function render(){let q=$('search').value.toLocaleLowerCase();let list=$('list');$('count').textContent=entries.length;let found=entries.map((e,i)=>({...e,_i:i})).filter(e=>(e.display_name||'').toLocaleLowerCase().includes(q));if(!found.length){list.innerHTML='<div class=\"empty\"><b>'+(entries.length?'Nenhum resultado':'Seu cofre está vazio')+'</b>'+(entries.length?'Tente outro termo.':'Adicione sua primeira senha para começar.')+'</div>';return}\n"
"list.innerHTML=found.map(e=>{let i=e._i,n=esc(e.display_name||'Sem nome'),v=esc(e.value||''),show=visible.has(i);return `<div class=\"item\" data-index=\"${i}\"><button class=\"drag-handle\" type=\"button\" title=\"Arrastar para reordenar\" aria-label=\"Arrastar para reordenar\">⠿</button><div class=\"avatar\">${esc((e.display_name||'?').trim().charAt(0).toUpperCase())}</div><div class=\"info\"><div class=\"name\">${n}</div><div class=\"secret\">${show?v:'••••••••••••'}</div></div><div class=\"item-actions\"><button class=\"iconbtn\" title=\"${show?'Ocultar':'Mostrar'} senha\" onclick=\"toggle(${i})\">${show?'◉':'◎'}</button><button class=\"iconbtn\" title=\"Editar\" onclick=\"openEditor(${i})\">✎</button><button class=\"iconbtn\" title=\"Excluir\" onclick=\"removeEntry(${i})\">×</button></div></div>`}).join('');bindDragHandles()}\n"
"let dragFrom=-1,dragTo=-1,dragHandle=null;\n"
"function bindDragHandles(){\n"
" document.querySelectorAll('.drag-handle').forEach(handle=>{\n"
"  handle.onpointerdown=e=>{\n"
"   if(e.pointerType==='mouse'&&e.button!==0)return;\n"
"   const card=handle.closest('.item');if(!card)return;\n"
"   dragFrom=Number(card.dataset.index);dragTo=dragFrom;dragHandle=handle;\n"
"   card.classList.add('dragging');\n"
"   handle.setPointerCapture?.(e.pointerId);\n"
"   e.preventDefault();\n"
"  };\n"
"  handle.onpointermove=e=>{\n"
"   if(dragFrom<0)return;\n"
"   const el=document.elementFromPoint(e.clientX,e.clientY);\n"
"   const card=el?.closest?.('.item');\n"
"   document.querySelectorAll('.item.drop-target').forEach(n=>n.classList.remove('drop-target'));\n"
"   if(card){dragTo=Number(card.dataset.index);if(dragTo!==dragFrom)card.classList.add('drop-target')}\n"
"   if(e.pointerType==='touch')e.preventDefault();\n"
"  };\n"
"  const finish=async()=>{\n"
"   if(dragFrom<0)return;\n"
"   const from=dragFrom,to=dragTo;\n"
"   dragFrom=-1;dragTo=-1;dragHandle=null;\n"
"   document.querySelectorAll('.item').forEach(n=>n.classList.remove('dragging','drop-target'));\n"
"   if(from!==to&&from>=0&&to>=0&&from<entries.length&&to<entries.length){\n"
"    const next=entries.slice();const moved=next.splice(from,1)[0];next.splice(to,0,moved);\n"
"    await persistOrder(next);\n"
"   }\n"
"  };\n"
"  handle.onpointerup=finish;handle.onpointercancel=finish;\n"
" });\n"
"}\n"
"async function persistOrder(next){\n"
" try{\n"
"  const r=await fetch('/api/passwords',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(next.map(e=>({display_name:e.display_name??e.name,value:e.value})))});\n"
"  const data=await r.json();if(!r.ok)throw Error(data.error||'Não foi possível salvar a ordem');\n"
"  entries=next;visible.clear();render();$('status').textContent='Ordem salva no dispositivo';toast('Ordem das senhas atualizada.');\n"
" }catch(e){toast(e.message,true);await loadData()}\n"
"}\n"
"function esc(s){return String(s).replace(/[&<>\"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',\"'\":'&#39;'}[c]))}\n"
"function toggle(i){if(visible.has(i))visible.delete(i);else visible.add(i);render()}\n"
"function openEditor(i=-1){editing=i;$('modalTitle').textContent=i<0?'Nova credencial':'Editar credencial';$('entryName').value=i<0?'':entries[i].display_name;$('entryValue').value=i<0?'':entries[i].value;['genUpper','genLower','genNumbers','genSymbols'].forEach(id=>$(id).checked=true);$('genLength').value=20;$('genLengthValue').textContent='20';$('modal').classList.add('open');setTimeout(()=>$('entryName').focus(),80)}\n"
"function generatePassword(){\n"
" const groups=[];\n"
" if($('genUpper').checked)groups.push('ABCDEFGHIJKLMNOPQRSTUVWXYZ');\n"
" if($('genLower').checked)groups.push('abcdefghijklmnopqrstuvwxyz');\n"
" if($('genNumbers').checked)groups.push('0123456789');\n"
" if($('genSymbols').checked)groups.push('!@#$%^&*()-_=+[]{};:,.?/');\n"
" if(!groups.length){toast('Selecione ao menos um tipo de caractere.',true);return}\n"
" const length=Math.max(Number($('genLength').value),groups.length);\n"
" const chars=groups.join('');let out='';\n"
" const randomIndex=max=>{const limit=Math.floor(4294967296/max)*max;const a=new Uint32Array(1);do{crypto.getRandomValues(a)}while(a[0]>=limit);return a[0]%max};\n"
" groups.forEach(g=>out+=g[randomIndex(g.length)]);\n"
" while(out.length<length)out+=chars[randomIndex(chars.length)];\n"
" let a=Array.from(out);for(let i=a.length-1;i>0;i--){let j=randomIndex(i+1);[a[i],a[j]]=[a[j],a[i]]}\n"
" $('entryValue').value=a.join('');$('entryValue').focus();toast('Senha forte gerada. Salve para confirmar.');\n"
"}\n"
"function closeEditor(){$('modal').classList.remove('open')}\n"
"async function saveEntry(){let name=$('entryName').value.trim(),value=$('entryValue').value;if(!name){toast('Informe um nome para a credencial.',true);return}if(!value){toast('Informe a senha.',true);return}let next=entries.map(e=>({...e}));if(editing<0)next.push({display_name:name,value});else next[editing]={display_name:name,value};await persist(next)}\n"
"async function removeEntry(i){if(!confirm('Excluir a credencial \"'+entries[i].display_name+'\"?'))return;let next=entries.filter((_,n)=>n!==i);await persist(next)}\n"
"async function persist(next){let b=$('saveBtn');b.disabled=true;try{let r=await fetch('/api/passwords',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(next)});let data=await r.json();if(!r.ok)throw Error(data.error||'Não foi possível salvar');entries=next;visible.clear();closeEditor();render();$('status').textContent='Salvo no dispositivo';toast('Alterações salvas com sucesso.')}catch(e){toast(e.message,true)}finally{b.disabled=false}}\n"
"$('modal').addEventListener('click',e=>{if(e.target===$('modal'))closeEditor()});\n"
"loadData();\n"
"</script>\n"
"</body></html>";

static void sendJsonError(int code, const String &message) {
  JsonDocument doc;
  doc["error"] = message;
  String out;
  serializeJson(doc, out);
  server.send(code, "application/json; charset=utf-8", out);
}

static void handleGetPasswords() {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const Entry &entry : entries) {
    JsonObject o = arr.add<JsonObject>();
    o["display_name"] = entry.name;
    o["value"] = entry.value;
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json; charset=utf-8", out);
}

static void handleSavePasswords() {
  String body = server.arg("plain");
  if (body.length() == 0 || body.length() > 16000) {
    sendJsonError(400, "Conteudo vazio ou grande demais.");
    return;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err || !doc.is<JsonArray>()) {
    sendJsonError(400, "JSON invalido: esperado uma lista.");
    return;
  }

  std::vector<Entry> updated;
  JsonArray arr = doc.as<JsonArray>();
  if (arr.size() > 60) {
    sendJsonError(400, "Limite de 60 credenciais.");
    return;
  }

  for (JsonVariant item : arr) {
    if (!item.is<JsonObject>()) {
      sendJsonError(400, "Cada item precisa ser um objeto.");
      return;
    }
    const char *name = item["display_name"] | "";
    const char *value = item["value"] | "";
    if (strlen(name) == 0 || strlen(name) > 48 || strlen(value) == 0 || strlen(value) > 160) {
      sendJsonError(400, "Nome ou senha vazio, ou acima do limite permitido.");
      return;
    }
    updated.push_back({String(name), String(value)});
  }

  File f = LittleFS.open(JSON_PATH, "w");
  if (!f) {
    sendJsonError(500, "Nao foi possivel abrir o armazenamento.");
    return;
  }
  size_t written = f.print(body);
  f.close();
  if (written != body.length()) {
    sendJsonError(500, "Falha ao gravar os dados.");
    return;
  }

  entries = updated;
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

void runWebEditMode() {
  showMessage("MODO EDICAO", "Iniciando Wi-Fi...");
  waitRelease();

  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  if (!WiFi.softAP(AP_SSID, AP_PASSWORD)) {
    showMessage("Erro no Wi-Fi", "Nao foi possivel", "iniciar o ponto AP");
    delay(3000);
    WiFi.mode(WIFI_OFF);
    return;
  }

  if (!loadPasswords() && fsOk) {
    // Permite abrir o painel mesmo se o arquivo estiver vazio ou invalido.
    entries.clear();
  }

  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html; charset=utf-8", WEB_PAGE);
  });
  server.on("/api/passwords", HTTP_GET, handleGetPasswords);
  server.on("/api/passwords", HTTP_POST, handleSavePasswords);
  server.onNotFound([]() {
    server.sendHeader("Location", "/", true);
    server.send(302, "text/plain", "");
  });
  server.begin();

  showMessage("WI-FI AP", "NapKey", "192.168.4.1");
  uint32_t start = millis();
  while (millis() - start < WEB_TIMEOUT_MS) {
    server.handleClient();
    if (btnDown()) {
      waitRelease();
      break;
    }
    delay(2);
  }

  server.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  showMessage("Modo edicao", "Encerrado");
  delay(500);
}

// ------------------------------- Modos --------------------------------
void typeText(const String &text) {
  // garante que o PC ja reconheceu o teclado
  while (millis() - usbStartMs < USB_ENUM_MS) delay(10);

  for (size_t i = 0; i < text.length(); i++) {
    Keyboard.write((uint8_t)text[i]);
    delay(10);
  }
  if (PRESS_ENTER_AFTER) {
    Keyboard.write(KEY_RETURN);
    delay(10);
  }
  delay(100);
}

void runNormalMode() {
  Keyboard.begin();
  USB.productName("NapKey");
  USB.begin();
  usbStartMs = millis();

  if (!loadPasswords()) {
    showMessage("Erro:", loadError, "Segure 2s p/ editar");
    delay(3500);
    return;
  }

  if (entries.empty()) {
    showMessage("SEM SENHAS", "Adicione pelo Wi-Fi");
    delay(1800);
    return;
  }

  int idx = 0;
  oledSelectedIndex = idx;
  drawSelectedEntry(idx, 0);
  uint32_t lastActivity = millis();

  while (millis() - lastActivity < IDLE_TIMEOUT_MS) {
    uint8_t p = readPress(200);
    if (p == P_NONE) continue;
    lastActivity = millis();

    if (p == P_SHORT) {
      idx = (idx + 1) % entries.size();
      oledSelectedIndex = idx;
      drawSelectedEntry(idx, 0);
    } else {  // P_LONG
      showMessage("DIGITANDO", entries[idx].name);
      typeText(entries[idx].value);
      showMessage("PRONTO", "Senha digitada!");
      delay(1100);
      return;  // volta a dormir
    }
  }
}

// ------------------------------- Arduino ------------------------------
void setup() {
  pinMode(BTN_PIN, INPUT_PULLUP);
  uint32_t t0 = millis();
  bool held = btnDown();  // acordou com o botao pressionado?

  Wire.begin(PIN_SDA, PIN_SCL);
  displayOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (displayOk) {
    display.ssd1306_command(SSD1306_DISPLAYON);
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(3);
    const char *bootName = "NapKey";
    int16_t bx, by;
    uint16_t bw, bh;
    display.getTextBounds(bootName, 0, 0, &bx, &by, &bw, &bh);
    display.setCursor((128 - (int)bw) / 2, 23);
    display.print(bootName);
    display.display();
    delay(1200);
  }

  fsOk = LittleFS.begin(true);  // formata na primeira vez

  // Toque extra longo? (mede desde o inicio do boot)
  bool editMode = false;
  if (held) {
    while (btnDown()) {
      if (millis() - t0 >= XLONG_PRESS_MS) {
        editMode = true;
        break;
      }
      delay(5);
    }
    delay(20);
  }

  if (editMode) runWebEditMode();
  else runNormalMode();

  goSleep();
}

void loop() {
  // nunca chega aqui
}
