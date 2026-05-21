#include <Arduino.h>
#include <WiFi.h>
#include <DNSServer.h>
#include <WebServer.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <vector>


/**
 * --- CHAT ROOM CONFIGURATION ---
 * SSID: The name of the open WiFi network.
 * MAX_MESSAGES: Limit to prevent memory/heap exhaustion.
 * MAX_ROOMS: Limit to prevent unbounded storage growth.
 */
const char* ssid = "Chat Room";
const byte DNS_PORT = 53;
const char* MSG_FILE = "/chat_history.txt";
const char* ROOMS_FILE = "/rooms.txt";
const int MAX_MESSAGES = 150;
const int MAX_ROOMS = 20;
const char* DEFAULT_ROOM = "Chatroom 1";

DNSServer dnsServer;
WebServer server(80);
Preferences prefs;

struct Message {
    String room;
    String userID; // We use the client's IP address as a unique ID
    String text;
    unsigned long ts;
};

std::vector<Message> chatBuffer;
std::vector<String> roomList;

String sanitizeToken(String s) {
    s.replace("|", " ");
    s.replace("\n", " ");
    s.replace("\r", " ");
    s.trim();
    return s;
}

String escapeHTML(const String& input) {
    String out;
    out.reserve(input.length() + 16);
    for (size_t i = 0; i < input.length(); i++) {
        char c = input[i];
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (c == '\'') out += "&#39;";
        else out += c;
    }
    return out;
}

String escapeJSON(const String& input) {
    String out;
    out.reserve(input.length() + 16);
    for (size_t i = 0; i < input.length(); i++) {
        char c = input[i];
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

bool roomExists(const String& roomName) {
    for (const auto& r : roomList) {
        if (r == roomName) return true;
    }
    return false;
}

String getRoomFromRequest() {
    String room = DEFAULT_ROOM;
    if (server.hasArg("room")) {
        room = sanitizeToken(server.arg("room"));
    }
    if (room.length() == 0 || !roomExists(room)) {
        return DEFAULT_ROOM;
    }
    return room;
}

bool addRoom(String roomName) {
    roomName = sanitizeToken(roomName);
    if (roomName.length() == 0 || roomName.length() > 24) return false;
    if (roomList.size() >= MAX_ROOMS) return false;
    if (roomExists(roomName)) return false;
    roomList.push_back(roomName);
    return true;
}

void saveRooms() {
    File file = LittleFS.open(ROOMS_FILE, "w");
    if (!file) return;
    for (const auto& room : roomList) {
        file.println(room);
    }
    file.close();
}

void loadRooms() {
    roomList.clear();
    if (!LittleFS.exists(ROOMS_FILE)) {
        roomList.push_back(DEFAULT_ROOM);
        saveRooms();
        return;
    }

    File file = LittleFS.open(ROOMS_FILE, "r");
    if (!file) {
        roomList.push_back(DEFAULT_ROOM);
        return;
    }

    while (file.available()) {
        String room = sanitizeToken(file.readStringUntil('\n'));
        if (room.length() == 0) continue;
        if (!roomExists(room)) roomList.push_back(room);
        if (roomList.size() >= MAX_ROOMS) break;
    }
    file.close();

    if (roomList.empty()) {
        roomList.push_back(DEFAULT_ROOM);
        saveRooms();
    }
}

// --- Helper: Get Nickname from Preferences ---
// Maps a userID (IP) to a chosen nickname. Defaults to "Guest_XXX"
String getNickname(String id) {
    prefs.begin("nicks", true);
    String n = prefs.getString(id.c_str(), "Guest_" + id.substring(id.lastIndexOf('.') + 1));
    prefs.end();
    return n;
}

// --- Persistence Logic ---
void loadMessages() {
    if (!LittleFS.exists(MSG_FILE)) return;
    File file = LittleFS.open(MSG_FILE, "r");
    while (file.available()) {
        String line = file.readStringUntil('\n');
        line.trim();
        if (line.length() == 0) continue;

        int firstSep = line.indexOf('|');
        int secondSep = line.indexOf('|', firstSep + 1);
        int thirdSep = line.indexOf('|', secondSep + 1);
        if (firstSep != -1 && secondSep != -1 && thirdSep != -1) {
            unsigned long ts = (unsigned long) line.substring(0, firstSep).toInt();
            String room = line.substring(firstSep + 1, secondSep);
            String user = line.substring(secondSep + 1, thirdSep);
            String text = line.substring(thirdSep + 1);
            if (!roomExists(room)) addRoom(room);
            chatBuffer.push_back({room, user, text, ts});
        } else {
            // Backward compatibility with old format: user|text
            int sep = line.indexOf('|');
            if (sep != -1) {
                chatBuffer.push_back({DEFAULT_ROOM, line.substring(0, sep), line.substring(sep + 1), 0});
            }
        }
    }
    file.close();
}

void saveMessages() {
    File file = LittleFS.open(MSG_FILE, "w");
    if (!file) return;
    for (const auto& msg : chatBuffer) {
        file.printf("%lu|%s|%s|%s\n", msg.ts, msg.room.c_str(), msg.userID.c_str(), msg.text.c_str());
    }
    file.close();
}

// --- HTML Fragments ---
// Returns ONLY the inner HTML of the chat messages
String getMessagesHTML(const String& room) {
    String clientID = server.client().remoteIP().toString();
    String html = "";
    bool hasMessages = false;

    for (const auto& msg : chatBuffer) {
        if (msg.room != room) continue;
        hasMessages = true;
        String nick = getNickname(msg.userID);
        bool isMe = (msg.userID == clientID);
        html += "<div class='msg " + String(isMe ? "me" : "") + "'>";
        html += "<span class='meta'>" + escapeHTML(nick) + "</span>" + escapeHTML(msg.text) + "</div>";
    }

    if (!hasMessages) {
        html += "<div class='empty'>No messages yet in this room. Say hi.</div>";
    }

    return html;
}

String getRoomsJSON() {
    String json = "[";
    for (size_t i = 0; i < roomList.size(); i++) {
        if (i > 0) json += ",";
        json += "\"" + escapeJSON(roomList[i]) + "\"";
    }
    json += "]";
    return json;
}

String getExportJSON() {
    String json = "{\"rooms\":" + getRoomsJSON() + ",\"messages\":[";
    bool first = true;
    for (const auto& msg : chatBuffer) {
        if (!first) json += ",";
        first = false;
        json += "{\"room\":\"" + escapeJSON(msg.room) + "\",";
        json += "\"user_id\":\"" + escapeJSON(msg.userID) + "\",";
        json += "\"nickname\":\"" + escapeJSON(getNickname(msg.userID)) + "\",";
        json += "\"text\":\"" + escapeJSON(msg.text) + "\",";
        json += "\"timestamp\":" + String(msg.ts) + "}";
    }
    json += "]}";
    return json;
}

// Returns the full page structure
String getFullHTML() {
    String clientID = server.client().remoteIP().toString();
    String currentNick = getNickname(clientID);

    String html = R"=====(
<!DOCTYPE html><html><head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1">
<title>ESP32 Chat</title>
<link href="https://fonts.googleapis.com/css2?family=Share+Tech+Mono&family=Exo+2:wght@400;700&display=swap" rel="stylesheet">
<style>
    :root {
        --bg: #070b12;
        --panel: #0d121b;
        --line: #1f2d3e;
        --text: #c7d8ea;
        --muted: #60809c;
        --accent: #3f8cff;
        --accent2: #f59e0b;
        --me-bg: #0b2134;
        --them-bg: #111923;
    }
    * { box-sizing: border-box; }
    body {
        margin: 0;
        min-height: 100vh;
        color: var(--text);
        font-family: "Share Tech Mono", monospace;
        background:
            radial-gradient(circle at 12% 5%, rgba(0, 233, 210, 0.14), rgba(0, 233, 210, 0) 36%),
            radial-gradient(circle at 88% 0%, rgba(255, 89, 199, 0.10), rgba(255, 89, 199, 0) 35%),
            var(--bg);
        overflow: hidden;
    }
    body::before {
        content: "";
        position: fixed;
        inset: 0;
        pointer-events: none;
        background: repeating-linear-gradient(0deg, transparent, transparent 2px, rgba(0, 233, 210, 0.03) 2px, rgba(0, 233, 210, 0.03) 4px);
        z-index: 5;
    }
    body.light {
        --bg: #eef3f9;
        --panel: #f9fcff;
        --line: #c8d8ea;
        --text: #15314d;
        --muted: #56708a;
        --accent: #2563eb;
        --accent2: #d97706;
        --me-bg: #dceeff;
        --them-bg: #edf4fb;
    }
    body.light::before {
        background: repeating-linear-gradient(0deg, transparent, transparent 2px, rgba(38, 99, 235, 0.025) 2px, rgba(38, 99, 235, 0.025) 4px);
    }
    .app {
        width: min(980px, 100%);
        height: 100vh;
        border: 1px solid var(--line);
        background: var(--panel);
        overflow: hidden;
        display: grid;
        grid-template-rows: auto auto 1fr auto;
        position: relative;
        z-index: 10;
    }
    .top {
        display: flex;
        align-items: center;
        justify-content: space-between;
        gap: 8px;
        padding: 11px 14px;
        border-bottom: 1px solid var(--line);
        background: #0b1118;
    }
    .brand {
        display: flex;
        align-items: center;
        gap: 8px;
    }
    .title-wrap h2 {
        margin: 0;
        font-family: "Exo 2", sans-serif;
        letter-spacing: 1.6px;
        font-size: 1.05rem;
    }
    .subtitle {
        color: var(--muted);
        font-size: 0.74rem;
        margin-top: 2px;
    }
    .toolbar { display: flex; gap: 8px; }
    .room-bar {
        display: grid;
        grid-template-columns: 1fr;
        gap: 7px;
        padding: 10px 14px;
        border-bottom: 1px solid var(--line);
        background: #0c121b;
    }
    .room-list {
        display: flex;
        gap: 6px;
        overflow-x: auto;
        scrollbar-width: none;
    }
    .room-list::-webkit-scrollbar { display: none; }
    .room-pill {
        border: 1px solid var(--line);
        background: #101a25;
        color: var(--muted);
        padding: 7px 10px;
        border-radius: 999px;
        font-size: 0.78rem;
        cursor: pointer;
        white-space: nowrap;
    }
    .room-pill.active {
        color: var(--accent);
        border-color: var(--accent);
        box-shadow: inset 0 0 0 1px rgba(0, 233, 210, 0.25);
    }
    #chat-box {
        padding: 14px;
        overflow-y: auto;
        display: flex;
        flex-direction: column;
        gap: 7px;
        scroll-behavior: smooth;
    }
    .msg {
        background: var(--them-bg);
        border-left: 2px solid var(--line);
        padding: 9px 11px;
        border-radius: 4px;
        max-width: 84%;
        width: fit-content;
        word-break: break-word;
    }
    .msg.me {
        align-self: flex-end;
        background: var(--me-bg);
        border-left: none;
        border-right: 2px solid var(--accent);
    }
    .meta {
        font-size: 0.68rem;
        display: block;
        margin-bottom: 3px;
        color: var(--accent2);
        font-weight: bold;
    }
    .msg.me .meta {
        color: var(--accent);
        text-align: right;
    }
    .empty {
        margin: auto;
        color: var(--muted);
        border: 1px dashed var(--line);
        border-radius: 4px;
        padding: 12px;
        text-align: center;
    }
    .footer {
        padding: 10px 14px 12px;
        border-top: 1px solid var(--line);
        background: #0b1118;
    }
    .row {
        display: flex;
        gap: 8px;
        margin-top: 7px;
    }
    .meta-row {
        display: flex;
        justify-content: space-between;
        color: var(--muted);
        font-size: 0.72rem;
    }
    input {
        width: 100%;
        border: 1px solid var(--line);
        border-radius: 3px;
        background: #0b151f;
        color: var(--text);
        padding: 9px 11px;
        outline: none;
    }
    input:focus { border-color: var(--accent); }
    button {
        border: none;
        border-radius: 3px;
        padding: 9px 12px;
        font-weight: bold;
        cursor: pointer;
        color: #000;
        background: var(--accent);
        font-family: "Share Tech Mono", monospace;
    }
    button.alt { background: var(--accent2); }
    button.ghost {
        background: transparent;
        color: #ff6f7a;
        border: 1px solid #a62e3b;
    }
    button.mode {
        background: transparent;
        color: var(--accent);
        border: 1px solid var(--accent);
    }
    .status-dot {
        color: var(--accent);
    }
    @media (max-width: 760px) {
        .title-wrap h2 { font-size: 0.95rem; }
        .toolbar button { padding: 8px 10px; }
        .row { flex-direction: column; }
    }
</style>
</head><body>
    <div class="app">
        <div class="top">
            <div class="brand">
                <div class="title-wrap">
                    <h2>ESP32 CHAT</h2>
                    <div class="subtitle">Simple multi-room local chat. AP: Chat Room</div>
                </div>
            </div>
            <div class="toolbar">
                <button class="mode" id="theme-btn" type="button">Light mode</button>
                <button class="ghost" id="clear-btn" type="button">Clear All</button>
            </div>
        </div>
        <div class="room-bar">
            <div id="room-list" class="room-list"></div>
            <div class="row" style="margin-top:0;">
                <input id="new-room" maxlength="24" placeholder="Create room: Chatroom 2">
                <button class="alt" id="create-room-btn" type="button">Create</button>
            </div>
        </div>
        <div id="chat-box">)=====";

    html += getMessagesHTML(DEFAULT_ROOM);

    html += R"=====(</div>
        <div class="footer">
            <div class="meta-row">
                <span><span class="status-dot">●</span> <span id="status-text">LIVE</span></span>
                <span>User: <b id="nick-view">)=====" + escapeHTML(currentNick) + R"=====(</b> | Room: <b id="room-view">Chatroom 1</b></span>
            </div>
            <form id="nick-form" class="row">
                <input id="newnick" maxlength="15" placeholder="Rename yourself">
                <button class="alt" type="submit">Rename</button>
            </form>
            <form id="send-form" class="row">
                <input id="msg" placeholder="Transmit message" required autocomplete="off">
                <button type="submit">Send</button>
            </form>
        </div>
    </div>
    <script>
        const cb = document.getElementById('chat-box');
        const roomListEl = document.getElementById('room-list');
        const roomView = document.getElementById('room-view');
        const statusText = document.getElementById('status-text');
        const themeBtn = document.getElementById('theme-btn');
        let activeRoom = localStorage.getItem('activeRoom') || 'Chatroom 1';
        let fails = 0;

        function applyTheme(theme) {
            const isLight = theme === 'light';
            document.body.classList.toggle('light', isLight);
            themeBtn.textContent = isLight ? 'Dark mode' : 'Light mode';
            localStorage.setItem('chatTheme', isLight ? 'light' : 'dark');
        }

        function renderRooms(rooms) {
            roomListEl.innerHTML = '';
            rooms.forEach((room) => {
                const btn = document.createElement('button');
                btn.type = 'button';
                btn.className = 'room-pill' + (room === activeRoom ? ' active' : '');
                btn.textContent = room;
                btn.addEventListener('click', () => setRoom(room));
                roomListEl.appendChild(btn);
            });
        }

        function setRoom(room, shouldPoll = true) {
            activeRoom = room;
            localStorage.setItem('activeRoom', room);
            roomView.textContent = room;
            const pills = roomListEl.querySelectorAll('.room-pill');
            pills.forEach((pill) => pill.classList.toggle('active', pill.textContent === room));
            if (shouldPoll) refreshMessages(true);
        }

        async function refreshRooms() {
            const res = await fetch('/rooms');
            const rooms = await res.json();
            if (!rooms.includes(activeRoom)) {
                activeRoom = rooms[0] || 'Chatroom 1';
            }
            renderRooms(rooms);
            roomView.textContent = activeRoom;
        }

        async function refreshMessages(forceScroll) {
            try {
                const res = await fetch('/messages?room=' + encodeURIComponent(activeRoom));
                const newHtml = await res.text();
                if (cb.innerHTML !== newHtml) {
                    const nearBottom = cb.scrollHeight - cb.scrollTop <= cb.clientHeight + 90;
                    cb.innerHTML = newHtml;
                    if (forceScroll || nearBottom) cb.scrollTop = cb.scrollHeight;
                }
                fails = 0;
                statusText.textContent = 'LIVE';
            } catch (_) {
                fails++;
                statusText.textContent = 'LOST (' + fails + ')';
            }
        }

        document.getElementById('create-room-btn').addEventListener('click', async () => {
            const input = document.getElementById('new-room');
            const roomName = input.value.trim();
            if (!roomName) return;
            const fd = new URLSearchParams();
            fd.set('name', roomName);
            await fetch('/rooms', { method: 'POST', body: fd });
            input.value = '';
            await refreshRooms();
            const created = [...roomListEl.querySelectorAll('.room-pill')].some(p => p.textContent === roomName);
            if (created) setRoom(roomName);
        });

        document.getElementById('send-form').addEventListener('submit', async (e) => {
            e.preventDefault();
            const msgEl = document.getElementById('msg');
            const msg = msgEl.value.trim();
            if (!msg) return;
            const fd = new URLSearchParams();
            fd.set('msg', msg);
            fd.set('room', activeRoom);
            await fetch('/send', { method: 'POST', body: fd });
            msgEl.value = '';
            refreshMessages(true);
        });

        document.getElementById('nick-form').addEventListener('submit', async (e) => {
            e.preventDefault();
            const nickEl = document.getElementById('newnick');
            const nick = nickEl.value.trim();
            if (!nick) return;
            const fd = new URLSearchParams();
            fd.set('newnick', nick);
            await fetch('/setnick', { method: 'POST', body: fd });
            document.getElementById('nick-view').textContent = nick;
            nickEl.value = '';
            refreshMessages(false);
        });

        document.getElementById('clear-btn').addEventListener('click', async () => {
            const ok = confirm('Delete all messages from all rooms?');
            if (!ok) return;
            await fetch('/clearall', { method: 'POST' });
            refreshMessages(true);
        });

        themeBtn.addEventListener('click', () => {
            const lightOn = document.body.classList.contains('light');
            applyTheme(lightOn ? 'dark' : 'light');
        });

        (async () => {
            applyTheme(localStorage.getItem('chatTheme') || 'dark');
            await refreshRooms();
            setRoom(activeRoom, false);
            cb.scrollTop = cb.scrollHeight;
            document.getElementById('msg').focus();
            setInterval(() => refreshMessages(false), 2000);
            refreshMessages(true);
        })();
    </script>
</body></html>)=====";
    return html;
}

// --- Route Handlers ---
void handleRoot() { server.send(200, "text/html", getFullHTML()); }
void handleMessages() {
    String room = getRoomFromRequest();
    server.send(200, "text/html", getMessagesHTML(room));
}

void handleRoomsGet() {
    server.send(200, "application/json", getRoomsJSON());
}

void handleRoomsCreate() {
    if (!server.hasArg("name")) {
        server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing_name\"}");
        return;
    }
    String roomName = sanitizeToken(server.arg("name"));
    if (!addRoom(roomName)) {
        server.send(409, "application/json", "{\"ok\":false,\"error\":\"room_not_created\"}");
        return;
    }
    saveRooms();
    server.send(200, "application/json", "{\"ok\":true}");
}

void handleSend() {
    if (server.hasArg("msg")) {
        String id = server.client().remoteIP().toString();
        String text = sanitizeToken(server.arg("msg"));
        String room = DEFAULT_ROOM;
        if (server.hasArg("room")) {
            room = sanitizeToken(server.arg("room"));
            if (room.length() == 0) room = DEFAULT_ROOM;
            if (!roomExists(room)) {
                if (addRoom(room)) saveRooms();
                else room = DEFAULT_ROOM;
            }
        }

        if (text.length() == 0) {
            server.send(400, "application/json", "{\"ok\":false,\"error\":\"empty_message\"}");
            return;
        }

        if (chatBuffer.size() >= MAX_MESSAGES) chatBuffer.erase(chatBuffer.begin());
        chatBuffer.push_back({room, id, text, millis()});
        saveMessages();
    }
    server.send(200, "application/json", "{\"ok\":true}");
}

void handleSetNick() {
    if (server.hasArg("newnick")) {
        String id = server.client().remoteIP().toString();
        String newNick = sanitizeToken(server.arg("newnick"));
        newNick.trim();
        if(newNick.length() > 0) {
            prefs.begin("nicks", false);
            prefs.putString(id.c_str(), newNick);
            prefs.end();
        }
    }
    server.send(200, "application/json", "{\"ok\":true}");
}

void handleClearAll() {
    chatBuffer.clear();
    saveMessages();
    server.send(200, "application/json", "{\"ok\":true}");
}

void handleExport() {
    server.send(200, "application/json", getExportJSON());
}

// --- System Setup ---
void setup() {
    Serial.begin(115200);
    
    // Mount Filesystem
    if(!LittleFS.begin(true)) Serial.println("LittleFS Error");
    loadRooms();
    loadMessages();

    // WiFi Access Point
    WiFi.mode(WIFI_AP);
    WiFi.softAP(ssid);
    
    // DNS redirect to catch all traffic for Captive Portal
    dnsServer.start(DNS_PORT, "*", WiFi.softAPIP());

    server.on("/", handleRoot);
    server.on("/messages", handleMessages);
    server.on("/rooms", HTTP_GET, handleRoomsGet);
    server.on("/rooms", HTTP_POST, handleRoomsCreate);
    server.on("/send", HTTP_POST, handleSend);
    server.on("/setnick", HTTP_POST, handleSetNick);
    server.on("/clearall", HTTP_POST, handleClearAll);
    server.on("/export", HTTP_GET, handleExport);
    
    // Captive Portal Redirect
    server.onNotFound([]() {
        server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
        server.send(302, "text/plain", "");
    });

    server.begin();
    Serial.println("Chatroom is ready for connections.");
}

void loop() {
    dnsServer.processNextRequest();
    server.handleClient();
}
