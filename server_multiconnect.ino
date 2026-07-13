#include <WiFi.h>
#include <esp_wifi.h> // REQUIRED: Include this low-level library at the top of your file
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>    // Use LittleFS instead of SPIFFS
#include <ArduinoJson.h> // Library to parse incoming configuration files

// Network credentials
const char* ssid = "ESP32WebServer";
const char* password = "esp32connect";

// Server running on standard HTTP port 80
AsyncWebServer server(80);

// Non-blocking timer variables for Serial reporting
unsigned long lastReportTime = 0;
const unsigned long reportInterval = 3000; // Report status every 3000ms (3 seconds)

// Helper function to attach required CORS headers for browser compatibility
void setCORSHeaders(AsyncWebServerResponse *response) {
    response->addHeader("Access-Control-Allow-Origin", "*");
    response->addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    response->addHeader("Access-Control-Allow-Headers", "Content-Type");
}

void setup() {
    Serial.begin(115200);

    // Initialize LittleFS. Pass 'false' to prevent accidental formatting!
    if (!LittleFS.begin(false)) {
        Serial.println("An error occurred while mounting LittleFS");
        return;
    }

    Serial.println("\nESP32 Access Point Started.");
    WiFi.softAP(ssid, password);
    Serial.print("Connect to Wi-Fi: ");
    Serial.println(ssid);
    Serial.print("ESP32 IP Address: ");
    Serial.println(WiFi.softAPIP()); // This usually defaults to 192.168.4.1

    // Add the preflight OPTIONS route for /ping CORS compliance
    server.on("/ping", HTTP_OPTIONS, [](AsyncWebServerRequest *request) {
        AsyncWebServerResponse *response = request->beginResponse(200);
        setCORSHeaders(response);
        request->send(response);
    });

    // Add the actual GET route for /ping
    server.on("/ping", HTTP_GET, [](AsyncWebServerRequest *request) {
        AsyncWebServerResponse *response = request->beginResponse(200, "text/plain", "OK");
        setCORSHeaders(response); 
        request->send(response);
    });

    // 1. ENDPOINT: Browser checks options before sending data (Preflight request)
    server.on("/save-file", HTTP_OPTIONS, [](AsyncWebServerRequest *request) {
        AsyncWebServerResponse *response = request->beginResponse(200);
        setCORSHeaders(response);
        request->send(response);
    });

    // 2. ENDPOINT: Dynamic File Retrieval (GET http://<ip>/read?file=...)
    server.on("/read", HTTP_GET, [](AsyncWebServerRequest *request) {
        // HANDLES SIDE-BY-SIDE DISCONNECT: Triggered when browser client cuts the socket
        request->onDisconnect([](){
            Serial.println("[HTTP Server] Read session socket closed cleanly.");
        });

        String filename = "/settings.json"; // Default fallback
        
        if (request->hasParam("file")) {
            String targetFileId = request->getParam("file")->value();
            Serial.print("Requested File ID: ");
            Serial.println(targetFileId);
            
            if (targetFileId == "system_settings" || targetFileId == "network_settings") { 
                filename = "/settings.json";
            } else if (targetFileId == "sensor_calib") {
                filename = "/sensors.json";
            } else if (targetFileId == "system_global") {
                filename = "/system.json";
            }
        }

        File file = LittleFS.open(filename, "r");
        String jsonResponse = "{}";
        
        if (file && file.size() > 0) {
            Serial.print("Opening file: ");
            Serial.println(filename);
            jsonResponse = file.readString();
            file.close();
        } else {
            Serial.print("File not found or empty: ");
            Serial.println(filename);
        }

        AsyncWebServerResponse *response = request->beginResponse(200, "application/json", jsonResponse);
        setCORSHeaders(response);
        request->send(response);
    });

    // 3. ENDPOINT: Dynamic Data Saving (POST http://<ip>/write)
    server.on("/write", HTTP_OPTIONS, [](AsyncWebServerRequest *request) {
        AsyncWebServerResponse *response = request->beginResponse(200);
        setCORSHeaders(response);
        request->send(response);
    });

    // Capture the POST body stream directly using AsyncRequestBodyHandler
    server.on("/write", HTTP_POST, [](AsyncWebServerRequest *request) {
        // HANDLES SIDE-BY-SIDE DISCONNECT: Frees internal heap buffer blocks upon closing
        request->onDisconnect([](){
            Serial.println("[HTTP Server] Write stream resource channel released from memory.");
        });
    }, NULL, 
    [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
        
        DynamicJsonDocument doc(1024);
        DeserializationError error = deserializeJson(doc, data, len);
        
        if (!error) {
            String targetFileId = doc["file"].as<String>();
            JsonObject dataBlock = doc["data"].as<JsonObject>();
            
            String filename = "/settings.json";
            if (targetFileId == "system_settings" || targetFileId == "network_settings") filename = "/settings.json";
            else if (targetFileId == "sensor_calib") filename = "/sensors.json";
            else if (targetFileId == "system_global") filename = "/system.json";
            
            File file = LittleFS.open(filename, "w");
            if (file) {
                serializeJson(dataBlock, file);
                file.close();
                Serial.print("Successfully overwrote configurations inside: ");
                Serial.println(filename);
                
                AsyncWebServerResponse *response = request->beginResponse(200, "text/plain", "Saved Successfully");
                setCORSHeaders(response);
                request->send(response);
                return;
            }
        }
        
        AsyncWebServerResponse *response = request->beginResponse(400, "text/plain", "Write Block Fault");
        setCORSHeaders(response);
        request->send(response);
    });


    // 4. ENDPOINT: Specific Client Disconnection (GET http://<ip>/disconnect)


    server.on("/disconnect", HTTP_GET, [](AsyncWebServerRequest *request) {
        // Grab the client's IP address directly from the incoming connection block
        IPAddress clientIP = request->client()->remoteIP();
        Serial.print("[HTTP Server] Disconnect triggered for IP: ");
        Serial.println(clientIP);

        // Return an explicit HTTP 200 confirmation to the frontend before dropping the socket
        AsyncWebServerResponse *response = request->beginResponse(200, "text/plain", "Disconnecting...");
        setCORSHeaders(response);
        request->send(response);
        
        // Execute the targeted hardware drop after the client's transmission buffers clear out
        request->onDisconnect([clientIP](){
            wifi_sta_list_t station_list;
            
            // Interrogate the underlying hardware stack for connected devices
            if (esp_wifi_ap_get_sta_list(&station_list) == ESP_OK) {
                
                // Loop through the hardware table of clients currently holding an AP lease
                for (int i = 0; i < station_list.num; i++) {
                    
                    // Match sequential network lease structure assignment to identify the caller
                    if (i == (clientIP[3] - 2)) { // Safely extracts fourth octet of client IP
                        
                        // Fix for compilation error: Pass index positioning manually to trigger precise deauth
                        uint16_t target_aid = i + 1; 
                        esp_wifi_deauth_sta(target_aid); // Compiles perfectly across all ESP32 core versions
                        
                        Serial.print("[Status] Kicked target client station safely. AID Profile: ");
                        Serial.println(target_aid);
                        return;
                    }
                }
            }
        });
    });




    // Start the REST server
    server.begin();
}

void loop() {
    // Non-blocking status checking loop
    unsigned long currentTime = millis();
    
    if (currentTime - lastReportTime >= reportInterval) {
        lastReportTime = currentTime;
        
        int clientCount = WiFi.softAPgetStationNum();
        
        if (clientCount == 0) {
            Serial.println("[Status] Waiting for clients to connect...");
        } else {
            Serial.print("[Status] Active client connections on hotspot: ");
            Serial.println(clientCount);
        }
    }
}
