#include <Arduino.h>
#include <MD5Builder.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include "HWCDC.h"
#include "WString.h"
#include "WiFiType.h"
#include "ch32v003_swio.h"
#include "http_parser.h"
#include <ch32v003_prog.hpp>
#include <cstdint>
#include <mbedtls/base64.h>


#define SWIO_PIN 7

struct KSettings {
    const char* ssid = "ch32prog";
    const char* ssid_password = "12345678"; //не менее 8 символов!
    const char* host_name = "ch32prog";
    int host_port = 80;
    wifi_mode_t mode = WIFI_STA; // WIFI_
};

KSettings kprgcfg;


struct CmdResult{
  bool isOk;
  String resultTxt;
};




CmdResult processCommands(String cmdName, std::vector<String> arg){
  if (cmdName=="set_t1coeff") {
    if (arg.empty()){
      return {false, "\nset_t1coeff failed, argument not found\n"};
    } else {
      char* endPtr = nullptr;
      long val = strtol(arg[0].c_str(), &endPtr, 10);
      if (endPtr == arg[0].c_str() || *endPtr != '\0') {
        return {false, "\nset_t1coeff failed, invalid number format: " + arg[0]+"\n"};
      }
      int t1 = static_cast<int>(val);
      if (!CH32V003_prog::set_t1coeff(t1)) {
        return {false, "\nset_t1coeff failed, wrong value t1="+String(t1)+"\n"};
      } else {
        return {true, "\nset_t1coeff at t1="+String(t1)+"\n"};
      }
    }
  } else if (cmdName=="get_t1coeff") {
    int t1 = CH32V003_prog::get_t1coeff();
    return {true,"\nget_t1coeff is t1="+String(t1)+"\n"};
  } else if (cmdName=="is_connected") {
    bool connResult = CH32V003_prog::isConnected();
    if (connResult) {
      return {true, "\nDevice connected\n"};
    } else {
      return {true, "\nDevice disconnected\n"};
    }
  } else if (cmdName=="get_link_tcoeffs") {
    std::vector<int> availableT = CH32V003_prog::getLinkTCoefs();
    String coeffsList = "";
    for (size_t i = 0; i < availableT.size(); i++) {
      coeffsList += String(availableT[i]);
      if (i + 1 < availableT.size()) {
        coeffsList += ", ";
      }
    }
    if (availableT.empty()) return {false,"\nConnection not found\n"};
    return {true,"\nAvaliable t1coeffs:"+coeffsList+"\n"};
  } else if (cmdName=="get_best_link_coeff"){
    std::vector<int> availableT = CH32V003_prog::getLinkTCoefs();
    int bestT = CH32V003_prog::getBestLinkTCoeff(availableT, true);
    if (bestT>1) return {true,"\nBest t1coeff:"+String(bestT)+"\n"};
    return {false, "Best t1coeff not found"};
  } else if (cmdName=="connect"){
    std::vector<int> availableT = CH32V003_prog::getLinkTCoefs();
    int bestT = CH32V003_prog::getBestLinkTCoeff(availableT,true);
    if (bestT>2){
      if (CH32V003_prog::set_t1coeff(bestT)) return {true,"\nConnected (best quality) at t1coeff:"+String(bestT)+"\n"};
      else return {false,"\nFailed establish connection at t1coeff:"+String(bestT)+"\n"};
    } else {
      if (!availableT.empty()) {
        int averageT = CH32V003_prog::getBestLinkTCoeff(availableT,false);
        if (averageT>2) {
          if (CH32V003_prog::set_t1coeff(averageT)) return {true,"\nConnected (average quality) at t1coeff:"+String(averageT)+"\n"};
          else return {false,"\nFailed establish connection at t1coeff:"+String(averageT)+"\n"};
        }
      }
    }
    return {false,"Failed to establish connection"};
  } else if (cmdName=="get_device_id") {
    if (!CH32V003_prog::isConnected()){
      return {false, "Device not connected"};
    }
    uint32_t deviceId = CH32V003_prog::getDeviceId();
    uint32_t deviceUid[3] = {0};
    bool deviceUidFound = CH32V003_prog::getDeviceUID(deviceUid);
    if (deviceId==0 || !deviceUidFound) {
      return {false, "Failed to read device id or uuid"};
    } else {
      String deviceIdStr = CH32V003_prog::getDeviceIdString(deviceId);
      String deviceUidStr = CH32V003_prog::getDeviceUIDString(deviceUid);
      char buf[96];
      snprintf(buf, sizeof(buf), "\nDevice ID: %s, UID: %s\n", deviceIdStr.c_str(), deviceUidStr.c_str());
      return {true,  String(buf)};
    }
  } else if (cmdName=="read_option_bytes"){
    if (!CH32V003_prog::isConnected()){
      return {false, "Device not connected"};
    }
    uint32_t optionBytes[4] = {0};
    bool readBytes = CH32V003_prog::ReadOptionBytes(optionBytes);
    if (!readBytes) {
      return {false, "Failed to read device option bytes"};
    } else {
      String optionBytesStr = CH32V003_prog::OptionBytesToString(optionBytes);
      return {true, optionBytesStr};
    }

  } else if (cmdName=="link_test_internal") {
    for (int i=2;i<=20;i++){
      CH32V003_prog::set_t1coeff(i);
      delay(10);
      bool isConnected = CH32V003_prog::isConnected();
      Serial.printf("\nCheck t1coeff %i connection result %s", i, isConnected ? "true" : "false");
      delay(10);
      bool isConnected2 = CH32V003_prog::isConnected();
      Serial.printf("\nCheck t1coeff %i connection result %s", i, isConnected2 ? "true" : "false");
      delay(10);
      bool isConnected3 = CH32V003_prog::isConnected();
      Serial.printf("\nCheck t1coeff %i connection result %s", i, isConnected3 ? "true" : "false");
    }
    Serial.printf("\n");
    return {true,"TestComplete"};
  
  } else {
    return {false, "Unknown command"};
  };
};


class KWiFi{
    public:
        inline static bool isInited=false;
        static void initWifi(){
            isInited = false;
            Serial.printf("\nInit WiFi");
            bool initStaResult = false;
            bool initApResult = false;
            if (kprgcfg.mode == WIFI_STA) {
                Serial.printf("\nConfig mode is: STA");
                Serial.printf("\nWiFi trying to connect: %s", kprgcfg.ssid);
                initStaResult = _initSTA(15);
                if (initStaResult) {
                    Serial.printf("-connection complete");
                    isInited = true;
                    return;
                } else {
                    Serial.printf("-connection failed");
                }
            } 
            if (kprgcfg.mode == WIFI_STA && !initStaResult) {
                Serial.printf("\nSwitching to AP mode");
            }
            Serial.printf("\nWiFi AP creating: \"%s\" with pass:\"%s\"", kprgcfg.ssid, kprgcfg.ssid_password);
            initApResult = _initAp();
            if (initApResult) {
                Serial.printf("-connection complete. IP: %s", WiFi.localIP().toString().c_str());
            } else {
                Serial.printf("-failed");
            }
            if (!initStaResult && !initApResult){
                Serial.printf("\nWiFi init failed");
            } else {
                Serial.printf("\nWiFi init complete");
                isInited = true;
            }
            
        }
    
    private:
        static bool _initAp(){
            WiFi.mode(WIFI_AP);
            WiFi.setTxPower(WIFI_POWER_8_5dBm);
            bool result = WiFi.softAP(kprgcfg.ssid, kprgcfg.ssid_password);
            if (!result) WiFi.disconnect(true);
            return result;
        };

        static bool _initSTA(uint8_t count){
            if (count==0 || count>20) return false;

            uint8_t connection_count = 0;
            WiFi.mode(WIFI_STA);
            WiFi.setTxPower(WIFI_POWER_8_5dBm);
            bool result = false;
            WiFi.begin(kprgcfg.ssid, kprgcfg.ssid_password);
            while (WiFi.status()!= WL_CONNECTED && connection_count<count) {
                delay(500);
                connection_count++;
            }
            if (WiFi.status() == WL_CONNECTED){
                result = true;
            } 
            if (!result) WiFi.disconnect(true);
            return result;
        }
        
};

class KWebServer{
  private:
    inline static WebServer server{kprgcfg.host_port};
    

    static void handlePosts(String path) {
      Serial.println("POST путь: " + path);
      if (path == "/connect") {
        CmdResult result = processCommands("connect", {});
        if (result.isOk) {
          server.send(200, "text/plain", result.resultTxt);
        } else { 
          server.send(400,"text/plain", result.resultTxt);
        }
      } else if (path=="/get_device_id"){
        CmdResult result = processCommands("get_device_id", {});
        if (result.isOk) {
          result.resultTxt.trim();
          server.send(200, "text/plain", result.resultTxt);
        } else { 
          result.resultTxt.trim();
          server.send(400,"text/plain", result.resultTxt);
        }

      } else if (path=="/read_option_bytes") {
        CmdResult result = processCommands("read_option_bytes", {});
        if (result.isOk) {
          result.resultTxt.replace("\r","");
          result.resultTxt.trim();
          server.send(200, "text/plain", result.resultTxt);
        } else { 
          result.resultTxt.trim();
          server.send(400,"text/plain", result.resultTxt);
        }
      } else if (path=="/flash_firmware"){
        if (!server.hasArg("plain") || !server.hasArg("md5hash")) {
            server.send(400, "text/plain", "No firmware attached");
            return;
        }
        //считаем аргументы
        String payloadb64 = server.arg("plain");
        payloadb64.trim();
        //декодируем полученные base64 в чистые байты
        size_t b64len = payloadb64.length();
        size_t outputLen = 0;
        int ret = mbedtls_base64_decode(nullptr,0, &outputLen, reinterpret_cast<const unsigned char*>(payloadb64.c_str()), b64len);
        if (ret != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL && ret != 0) {
          server.send(400, "text/plain", "Invalid Base64 recived 'plain'");
          return;
        }
        if (outputLen > sizeof(CH32V003_prog::firmwareData)) {
            server.send(400, "text/plain", "Payload 'plain' too large (max 16KB)");
            return;
        }
        if (outputLen ==0) {
            server.send(400, "text/plain", "Payload 'plain' too small 0 bytes");
            return;
        }
        ret = mbedtls_base64_decode(
            CH32V003_prog::firmwareData, sizeof(CH32V003_prog::firmwareData), &outputLen,
            reinterpret_cast<const unsigned char*>(payloadb64.c_str()),
            b64len
        );
        if (ret == 0) {
            CH32V003_prog::firmwareSize = outputLen;
            payloadb64 = String(); 
        } else {
            CH32V003_prog::firmwareSize = 0;
            server.send(400, "text/plain", "Decode failed, err: " + String(ret));
            return;
        }
        if (CH32V003_prog::firmwareSize % 2!=00){
          CH32V003_prog::firmwareSize = 0;  
          server.send(400,"text/plain", "Firmware invalid alignment");  
          return;
        }
        //посчитаем сумму md5 сырых байт
        MD5Builder md5;
        md5.begin();
        md5.add(const_cast<uint8_t*>(CH32V003_prog::firmwareData),CH32V003_prog::firmwareSize);
        md5.calculate();
        String md5result = md5.toString();
        if (md5result != server.arg("md5hash")){
          server.send(400,"text/plain", "MD5 control check failed. Error while transmition");  
          return;
        }
        //если дошли до сюда значит можно попытаться записать прошивку
        ProgResult prgResult = CH32V003_prog::WriteWholeImage();
        if (prgResult.isOk){
          server.send(200,"text/plain",prgResult.resultTxt);
        } else {
          server.send(400,"text/plain",prgResult.resultTxt);
        }
      }
      /*
      else if (path=="/check_firmware") {
        if (!server.hasArg("plain")) {
          server.send(400,"text/plain","No firmware attached");
          return;
        }
        
        String payloadb64 = server.arg("plain");
        payloadb64.trim();
        size_t b64len = payloadb64.length();

        size_t outputLen = 0;
        int ret = mbedtls_base64_decode(nullptr,0, &outputLen, reinterpret_cast<const unsigned char*>(payloadb64.c_str()), b64len);
        if (ret != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL && ret != 0) {
          server.send(400, "text/plain", "Invalid Base64");
          return;
        }
        if (outputLen > sizeof(CH32V003_prog::firmwareData)) {
            server.send(413, "text/plain", "Payload too large (max 16KB)");
            return;
        }

        ret = mbedtls_base64_decode(
            CH32V003_prog::firmwareData, sizeof(CH32V003_prog::firmwareData), &outputLen,
            reinterpret_cast<const unsigned char*>(payloadb64.c_str()),
            b64len
        );
        if (ret == 0) {
            CH32V003_prog::firmwareSize = outputLen;
            payloadb64 = String(); 
            //server.send(200, "text/plain", "Decoded OK: " + String(CH32V003_prog::firmwareSize) + " bytes");
            // Здесь можно запускать процесс обновления из firmwareData
        } else {
            CH32V003_prog::firmwareSize = 0;
            server.send(500, "text/plain", "Decode failed, err: " + String(ret));
        }

              
        if (CH32V003_prog::firmwareSize==0){
          CH32V003_prog::firmwareSize = 0;  
          server.send(404,"text/plain", "Empty firmware");  
          return;
        } else if (CH32V003_prog::firmwareSize>16*1024) {
          CH32V003_prog::firmwareSize = 0;  
          server.send(404,"text/plain", "Firmware too big (greather than 16*1024)");  
          return;
        } else if (CH32V003_prog::firmwareSize % 2!=00){
          CH32V003_prog::firmwareSize = 0;  
          server.send(404,"text/plain", "Firmware invalid alignment");  
          return;
        }
        
        MD5Builder md5;
        md5.begin();
        md5.add(const_cast<uint8_t*>(CH32V003_prog::firmwareData),CH32V003_prog::firmwareSize);
        md5.calculate();
        CH32V003_prog::firmwareWriteFailString = "";
        CH32V003_prog::firmwareWriteSuccess = false;
        server.send(200,"text/plain", md5.toString());
      } else if (path=="/flash_firmware"){
        if (CH32V003_prog::firmwareSize>0 && CH32V003_prog::firmwareSize<=16384) {
          CH32V003_prog::firmwareAllowWrite = true;
          server.send(200,"text/plain", "Begin writing firmware");
        } else {
          server.send(404,"text/plain", "Wrong firmware size");
        }
      } else if (path=="/is_flash_firmware_complete") {
        if (CH32V003_prog::firmwareWriteSuccess) {
          server.send(200,"text/plain", "Flashing complete sucessfully");
        } else {
          server.send(200,"text/plain", CH32V003_prog::firmwareWriteFailString);
        }
      } else if (path=="/run_firmware") {
        CmdResult result = processCommands("run", {});
        if (result.isOk) {
          server.send(200, "text/plain", result.resultTxt);
        } else {
          server.send(400,"text/plain", result.resultTxt);
        }
      }*/

      else {
        server.send(404, "text/plain", "Unknown endpoint: " + path);
      }
    }

    static void handleRoot() {
      File file = LittleFS.open("/web/index.html","r");
      if (!file){
        server.send(404,"text/plain","File not found");
        Serial.printf("LittleFS failed to find /web/index.html");
      } else {
        server.streamFile(file,"text/html");

      }
    }

  public:
    
      inline static bool flashIsBegin = false;
      inline static bool flashIsComplete = false;
      inline static bool flashIsCompleteWithError = false;

      static void begin() {
        if (MDNS.begin(kprgcfg.host_name)) {
          MDNS.addService("http","tcp",kprgcfg.host_port);
          Serial.printf("\nmDNS started: http://%s.local\n", kprgcfg.host_name);
        } else {
          Serial.printf("\nmDNS failed to init");
        }

        // Обратите внимание: для передачи метода класса в server.on() 
        // лучше всего использовать лямбду []() { ... }
        server.on("/", HTTP_GET, []() {
            handleRoot();
        });
        auto postHandler = []() {
          handlePosts(server.uri());
        };
        server.on("/connect", HTTP_POST, postHandler);
        server.on("/get_device_id", HTTP_POST, postHandler);
        server.on("/read_option_bytes", HTTP_POST, postHandler);
        server.on("/flash_firmware", HTTP_POST, postHandler);
        //server.on("/check_firmware", HTTP_POST, postHandler);
        //server.on("/is_flash_firmware_complete", HTTP_POST, postHandler);
        //server.on("/run_firmware", HTTP_POST, postHandler);
        server.begin();
        Serial.printf("\nWebserver init complete at port:%i", kprgcfg.host_port);
    }

    static void loop() {
        server.handleClient();
    }

};


void setup() {
  // put your setup code here, to run once:
  delay(4000);
  Serial.begin(115200);
  Serial.print("\nInited serial");
  pinMode(SWIO_PIN,OUTPUT);
  pinMode(SWIO_PIN, INPUT_PULLUP);
  if (!LittleFS.begin(true)) {
    Serial.println("LittleFS failed to mount");
  } else {
    Serial.println("LittleFS mounted");
  }

  CH32V003_prog::init(SWIO_PIN);
  Serial.println("CH32V003_prog inited at GPIO:"+String(SWIO_PIN));
  KWiFi::initWifi();
  KWebServer::begin();
  Serial.print("\nver.261206.1651 Awaiting commands:\n");
};




void loop(){
    KConsoleCommand consoleCmd = KConsole::readCommand();
    if (consoleCmd.isValid()) {
      CmdResult cmdResult = processCommands(consoleCmd.name, consoleCmd.args);
      if (!cmdResult.isOk) {
        // \033[31m — включить красный текст, \033[0m — сбросить цвет обратно
        Serial.printf("\033[31mError: %s\033[0m\n", cmdResult.resultTxt.c_str());
      } else if (cmdResult.resultTxt.length() > 0) {
        Serial.println(cmdResult.resultTxt);
      }
    }
    KWebServer::loop();
    //CH32V003_prog::WriteWholeImage();
}


void loop1() {
  // put your main code here, to run repeatedly:


  SWIOState swio;
  memset(&swio, 0, sizeof(SWIOState));
  swio.pinmask = (1<<SWIO_PIN);
  swio.t1coeff = 5;


  MCFWriteReg32(&swio, DMSHDWCFGR, 0x5aa50000 | (1 << 10));
  
  uint32_t cfg = 0;
  int err = MCFReadReg32(&swio, DMCFGR, &cfg);
  Serial.printf("[--] err=%d, cfg=0x%08lX\n", err, cfg);

    Serial.printf("SWIO TEST");
  


  /*
  delay(10);
  for (int t = 1; t <= 20; t++) {
    delay(10);
    swio.t1coeff = t;
    MCFWriteReg32(&swio, DMSHDWCFGR, 0x5aa50000 | (1 << 10));
    MCFWriteReg32(&swio, DMCFGR, 0x5aa50000 | (1 << 10));
    uint32_t cfg = 0;
    int err = MCFReadReg32(&swio, DMCFGR, &cfg);

    if (err == 0 && cfg != 0xFFFFFFFF && (cfg & 0xFFFF) == (1 << 10)) {
      Serial.printf("[OK] t=%d -> cfg=0x%08lX\n", t, cfg);
    } else {
      Serial.printf("[--] t=%d -> err=%d, cfg=0x%08lX\n", t, err, cfg);
    }
    delay(20);
  }
  */
  Serial.println("--- END PASS (sleep 3s) ---\n");
  delay(5000);

}
