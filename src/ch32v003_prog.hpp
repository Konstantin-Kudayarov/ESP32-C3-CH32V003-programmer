#pragma once


#include "HWCDC.h"
#include "Print.h"
#include "WString.h"
#include "esp32-hal-gpio.h"
#include "esp32-hal.h"
#include "freertos/portmacro.h"
#include <Arduino.h>
#include <sys/signal.h>
#include <vector>

extern "C" {
    
    #include "ch32v003_swio.h"
    
    
}

/*
чипы с однопроводным интерфейсом:
    CH32V003
    
    CH32V003J4M6 chipId=0x003305x0 dcontrol=
    CH32V003A4M6 chipId=0x003205x0
    CH32V003F4U6 chipId=0x003105x0
    CH32V003F4P6 chipId=0x003005x0
    
    DMSTATUS = 
    Полная таблица всех 32 битов DMSTATUS
    Биты	Поле	Тип	Фикс. значение	Пояснение
    31:23	Reserved	Фикс.	0 (000000000)	Всегда нули.
    22	impebreak	Фикс.	1	Всегда 1 (аппаратная поддержка неявного ebreak).
    21:16	havereset, resumeack, nonexistent	Динамика	—	Зависят от сброса (19:18) и возобновления работы (17:16).
    15:12	unavail (13:12), Reserved (15:14)	Фикс.	0 (0000)	На одноядерном CH32V003 ядро всегда доступно, поэтому всегда 0.
    11:8	running (11:10), halted (9:8)	Динамика	—	Переключаются между 1100 (работает) и 0011 (остановлен).
    7	authenticated	Фикс.	1	В отладчике WCH нет парольной защиты Debug Module — всегда 1.
    6:4	authbusy, hasresethaltreq, confstrptrvalid	Фикс.	0 (000)	Не поддерживаются кристаллом — всегда нули.
    3:0	version	Фикс.	2 (0010)	Версия RISC-V Debug Spec v0.13 — всегда 0x2.

    
    Битовая карта регистра DMCFGR (0x7E)


    Биты	Имя (неофиц.)	Доступ	Назначение
    31:16	KEY	W (только запись)	Магический ключ 0x5AA5. Без него запись в младшие биты 15:0 полностью игнорируется чипом. При чтении всегда возвращает 0x0000.
    15:12	Reserved	R/W	Зарезервированы (всегда 0).
    11	SWIO_FAST / OUT_MODE	R/W	Вспомогательный флаг режима линии (в некоторых утилитах ставится в 1 для ускоренного отклика, но в CH32V003 обычно 0).
    10	SWIO_EN	R/W	Главный выключатель 1-wire интерфейса: 1 — ножка PD1 переведена в режим SWIO; 0 — интерфейс выключен, PD1 работает как обычный пин / NRST.
    9:8	T_CONFIG / DIV	R/W	Биты настройки задержки/делителя отклика на стороне чипа (по умолчанию 00).
    7:2	Reserved	R	Зарезервированы (всегда 0).
    1	RST_FLAG	R/W	Внутренний флаг сброса автомата SDI.
    0	DMACTIVE_MIRROR	R (только чтение)	Дублирует состояние бита dmactive из регистра DMCONTROL (0x10): 1 — модуль отладки активен, 0 — в сбросе.
*/

struct ProgResult {
  bool isOk;
  String resultTxt;
};

struct ReadByteResult{
    bool isRead;
    uint32_t data;

};

struct CritialSection{
    bool locked = false;
    CritialSection() {
        portDISABLE_INTERRUPTS();
    }

    ~CritialSection(){
        unlock();
    }

    void unlock() {
        if (locked) portENABLE_INTERRUPTS();
        locked = false;
    }
};

class CH32V003_prog {
public:
    // Объявление и инициализация прямо в .hpp (C++17)
    inline static size_t firmwareSize = 0;
    inline static uint8_t firmwareData[16 * 1024];
    inline static uint8_t firmwareTmpData[16 * 1024];

    inline static SWIOState _swio = {0,0,0,0,0,0,0};
    inline static uint8_t _pin = 4;
    inline static bool _is_init = false;
    

    static void init(uint8_t swio_pin) {
        pinMode(_pin, OUTPUT);
        pinMode(_pin, INPUT_PULLUP);
        digitalWrite(_pin, HIGH);

        _pin = swio_pin;
        _swio = {0,0,0,0,0,0,0};
        _swio.pinmask = (1 << _pin);
        _swio.t1coeff = 10;
        _is_init = true;
    }


    #define CORE_STATE_UNKNOWN 0
    #define CORE_STATE_RUNNING 1
    #define CORE_STATE_STOPPED 2

    static int getCoreState(){
        uint32_t status = 0;
        for (int i = 0; i < 10; i++){
            if (MCFReadReg32(&_swio, 0x11, &status) == 0 && status != 0 && status != 0xFFFFFFFF) {
                if (status & (1 << 9)) return CORE_STATE_STOPPED;  // Бит 9: allhalted
                if (status & (1 << 11)) return CORE_STATE_RUNNING; // Бит 11: allrunning
            }
            delay(10);
        }
        return CORE_STATE_UNKNOWN; // Нет связи по SWIO или статус не определен
    }

    static bool StopCore() {
        // 1. Сбрасываем Debug Module
        MCFWriteReg32(&_swio, 0x10, 0x00000000);
        delay(1);

        // 2. Включаем DM (dmactive=1) и запрашиваем остановку (haltreq=1)
        MCFWriteReg32(&_swio, 0x10, 0x80000001);
        delay(2);

        // 3. Проверяем в DMSTATUS (0x11), что ядро действительно остановилось (allhalted = бит 9, 0x200)
        uint32_t status = 0;
        for (int i = 0; i < 10; i++) {
            if (MCFReadReg32(&_swio, 0x11, &status) != 0) {
                Serial.println("Stop core failed. Cant read 0x11");
            } else {
                if (status & (1 << 9)) {
                    Serial.println("Stop core stopped");
                    // Снимаем флаг запроса haltreq, оставляя dmactive = 1
                    MCFWriteReg32(&_swio, 0x10, 0x00000001);
                    return true;
                } else {
                    Serial.printf("Stop core attempt %d failed: status %08x\n", i, status);
                    // Повторно запрашиваем остановку
                    MCFWriteReg32(&_swio, 0x10, 0x80000001);
                }
            }
            delay(2);
        }
        return false;
    }

    static bool isConnected(){
        if (!_is_init) {
            Serial.printf("\nConnection check failed. Not inited");
            return false;
        }
        uint32_t cfgRead = 0;
        int cfgReadError = MCFReadReg32(&_swio, DMCFGR, &cfgRead);
        if (cfgReadError==0 && cfgRead !=0xFFFFFFFF && (cfgRead & (1<<10))) {
            return true;

        }
        MCFWriteReg32(&_swio, DMSHDWCFGR, 0x5aa50000 | (1 << 10));
        MCFWriteReg32(&_swio, DMCFGR, 0x5aa50000 | (1 << 10));
        uint32_t cfg = 0;
        int err = MCFReadReg32(&_swio, DMCFGR, &cfg);
        if (err == 0 && cfg != 0xFFFFFFFF && (cfg >> 16) == 0x5AA5) {
            return true;
        }
        return false;
    }

    static bool prepareDeviceToCommunication(){
        if (!isConnected()){
            String resultStr = "prepareDeviceToCommunication failed, no connection";
            Serial.println(resultStr);
        }

        int coreState = getCoreState();
        if (coreState==CORE_STATE_UNKNOWN){
            String resultStr = "prepareDeviceToCommunication failed. Core state unknown";
            Serial.println(resultStr);
            return false;            
        } else if (coreState == CORE_STATE_RUNNING){
            if (!StopCore()){
                String resultStr = "prepareDeviceToCommunication failed. Core is not stopped";
                Serial.println(resultStr);
                return false;
            }
        };
        return true;
    }

    static bool set_t1coeff(int t1){
        if (t1<2 || t1>20){
            Serial.printf("\nSet t1 coeff failed. Wrong value=%i should be in [2,20]",t1);
            return false;
        };
        _swio.t1coeff = t1;
        return true;
    }

    static int get_t1coeff(){
        return _swio.t1coeff;
    }
    
    #define LINK_QUALITY_GOOD 2
    #define LINK_QUALITY_AVERAGE 1
    #define LINK_QUALITY_UNKNOWN 0

    static int getLinkQuality(){
        int result = LINK_QUALITY_AVERAGE;
        // 2. Набор стресс-паттернов для проверки таймингов (длинные/короткие импульсы)
        const uint32_t patterns[] = {
            0x00000000, 0xFFFFFFFF,
            0x55555555, 0xAAAAAAAA,
            0x33333333, 0xCCCCCCCC,
            0x0F0F0F0F, 0xF0F0F0F0,
            0x00FF00FF, 0xFF00FF00,
            0x12345678, 0x87654321
        };
        // Сохраняем исходное значение DATA0 (0x04), чтобы не сломать контекст
        uint32_t origData0 = 0;
        if (MCFReadReg32(&_swio, 0x04, &origData0) != 0) {
            Serial.printf("\nConnection quality check failed. Can't read data (0x04 cmd)");
            return LINK_QUALITY_UNKNOWN;
        }
        result = LINK_QUALITY_GOOD;
        // Прогоняем паттерны несколько раз
        for (int pass = 0; pass < 4 && result == LINK_QUALITY_GOOD; pass++) {
            for (uint32_t pat : patterns) {
                MCFWriteReg32(&_swio, 0x04, pat);
                uint32_t readBack = 0;
                if (MCFReadReg32(&_swio, 0x04, &readBack) != 0) {
                    Serial.printf("\ngetLinkQuality failed. Failed to execute (0x04 cmd)");
                    result = LINK_QUALITY_UNKNOWN; // Ошибка тайминга или таймаут бита
                    break;
                }
                if (readBack != pat){
                    result = LINK_QUALITY_AVERAGE;
                    break;
                }
            }
        }
        
        if (result==LINK_QUALITY_GOOD) {
            uint32_t fixedVal = patterns[2];
            MCFWriteReg32(&_swio, 0x04, fixedVal);
            for (int i = 0; i < 20 && result == LINK_QUALITY_GOOD; i++) {
                uint32_t checkStatus = 0;
                if (MCFReadReg32(&_swio, 0x04, &checkStatus) != 0)  {
                    Serial.printf("\ngetLinkQuality failed. Failed to read back check status: %i", checkStatus);
                    result = LINK_QUALITY_UNKNOWN;
                    break;
                } 
                if (checkStatus != fixedVal) {
                    result = LINK_QUALITY_AVERAGE;
                    break;
                }
            }
        }
        // Восстанавливаем DATA0
        MCFWriteReg32(&_swio, 0x04, origData0);
        // 3. Проверка стабильности чтения неизменяемого регистра (20 раз подряд)
        return result;
    }


    /*Находит все возможные коэффициенты на которых есть возможность чтения записи*/
    static std::vector<int> getLinkTCoefs(){
        std::vector<int> foundT;
        int oldT = _swio.t1coeff;
        for (int i=2;i<=20;i++){
            delay(10);
            _swio.t1coeff = i;
            if (isConnected()) foundT.push_back(i);
        }
        _swio.t1coeff = oldT;
        return foundT;
    }

    /*Находит наилучший коэффициент для связи*/
    static int getBestLinkTCoeff(std::vector<int> availableT, bool checkQuality){
        std::vector<int> bestT;
        String funcName = "getBestLinkTCoeff";
        if (availableT.empty()) return -1;
        
        if (checkQuality) {
            int oldT = _swio.t1coeff;
            for (size_t i = 0; i < availableT.size(); i++) {
                if (getLinkQuality()==LINK_QUALITY_GOOD) bestT.push_back(availableT[i]);
            }
            _swio.t1coeff = oldT;

        } else {
            bestT = availableT;
        }
        if (bestT.empty()) return -1;
        int bestStart = 0, bestLen = 1;
        int curStart = 0, curLen = 1;
        for (size_t i = 1; i < bestT.size(); i++) {
            if (bestT[i] == bestT[i - 1] + 1) {
                curLen++;
                if (curLen > bestLen) {
                    bestLen = curLen;
                    bestStart = curStart;
                }
            } else {
                curStart = i;
                curLen = 1;
            }
        }
        // Берем элемент ровно из середины найденного рабочего списка
        return bestT[bestStart + bestLen / 2];
    }


    static uint32_t getDeviceId(void){
        uint32_t chipId = 0;
        ResetInternalProgrammingState(&_swio);
        if (!prepareDeviceToCommunication()){
            Serial.printf("Failed to read device id. Not ready to recieve commands");
            return 0;
        }

        {
            CritialSection lock;
            if (!wakeUpSWIO()) {
                lock.unlock();
                Serial.printf("Failed to read device id: wake up SWIO failed");
                return false;
            }
            if (ReadWord(&_swio, 0x1FFFF7C4, &chipId)!=0){
                Serial.printf("\nGet device id failed...Can't read data register");
            }
        } 

        return chipId;
    }

    static bool getDeviceUID(uint32_t uid[3]){
        uid[0] = 0;
        uid[1] = 0;
        uid[2] = 0;
        String funcName = "getDeviceId";
        ResetInternalProgrammingState(&_swio);
        if (!prepareDeviceToCommunication()){
            Serial.printf("Failed to read device id. Not ready to recieve commands");
            return false;
        }
        {
            CritialSection lock;
            
            if (!wakeUpSWIO()) {
                lock.unlock();
                Serial.printf("Failed to device uuid: wake up SWIO failed");
                return false;
            }
            if (ReadWord(&_swio, 0x1FFFF7E8, &uid[0])!=0) {
                lock.unlock();
                return false;
            }
            if (ReadWord(&_swio, 0x1FFFF7EC, &uid[1])!=0) {
                lock.unlock();
                return false;
            }
            if (ReadWord(&_swio, 0x1FFFF7F0, &uid[2])!=0) {
                lock.unlock();
                return false;
            }
        }
        return true;
    }
   

    static uint16_t getDeviceFlashSize(void){
        String funcName = "getDeviceFlashSize";
        if (!prepareDeviceToCommunication()){
            Serial.printf("Failed to read device id. Not ready to recieve commands");
            return 0;
        }
        uint32_t raw = 0;
        if (ReadWord(&_swio, 0x1FFFF7E0, &raw) != 0) {
            Serial.printf("\nGet device flash size failed...Can't read data register");
            return 0;
        }
        return (uint16_t)(raw & 0xFFFF); // Вернет 16 (в килобайтах)
    }

    static String getDeviceIdString(uint32_t chipId){
        uint16_t devType = (chipId >> 16) & 0xFFFF;
        uint16_t revId   = chipId & 0xFFFF;

        const char* model = "Unknown CH32";
        switch (devType) {
            case 0x0030: model = "CH32V003F4P6 (TSSOP20)"; break;
            case 0x0031: model = "CH32V003F4U6 (QFN20)";   break;
            case 0x0032: model = "CH32V003A4M6 (SOP16)";   break;
            case 0x0033: model = "CH32V003J4M6 (SOP8)";    break;
        }

        char buf[64];
        snprintf(buf, sizeof(buf), "%s (ID: 0x%08X, Rev: 0x%04X)", model, chipId, revId);
        return String(buf);

    }

    static String getDeviceUIDString(uint32_t uid[3]){
        char buf[32];
        // Выводим 96 бит (24 HEX-символа) от старшего слова к младшему
        snprintf(buf, sizeof(buf), "%08X-%08X-%08X", uid[2], uid[1], uid[0]);
        return String(buf);
    }

    
    static String OptionBytesToString(const uint32_t ob[4]) {
        uint8_t rdpr  = ob[0] & 0xFF;
        uint8_t user  = (ob[0] >> 16) & 0xFF;
        uint8_t data0 = ob[1] & 0xFF;
        uint8_t data1 = (ob[1] >> 16) & 0xFF;
        uint16_t wrpr = ((ob[2] >> 16) & 0xFF) << 8 | (ob[2] & 0xFF);

        const char* states[] = { "enabled", "disabled", "readonly", "writable"};

        // Базовые строки (всего 24 пункта: 8 настроек + 16 секторов Flash по 1 КБ)
        String items[24] = {
            "Flash Read protection: ",
            "IWDG (watchdog) auto-start at power on: ",
            "Reset device on STOP: ",
            "Reset device on STANDBY: ",
            "Pin PD7 mode: ",
            "Boot source: ",
            "DATA0: ",
            "DATA1: "
        };

        // 1. Read protection (RDPR == 0xA5 означает выключена)
        items[0] += (rdpr == 0xA5) ? states[1] : states[0];

        // 2. USER биты (в чипе 0 = включено, 1 = выключено)
        items[1] += (user & (1 << 0)) ? states[1] : states[0]; // IWDG_SW
        items[2] += (user & (1 << 1)) ? states[1] : states[0]; // STOP_RST
        items[3] += (user & (1 << 2)) ? states[1] : states[0]; // STANDBY_RST

        // 3. PD7 / NRST (биты 4:3)
        const char* rst_modes[] = { "NRST (128us)", "NRST (1ms)", "NRST (12ms)", "GPIO" };
        items[4] += rst_modes[(user >> 3) & 0x03];

        // 4. Источник загрузки (бит 5)
        items[5] += (user & (1 << 5)) ? "System Bootloader" : "User Flash addr: 0x08000000";

        // 5. Пользовательские байты DATA0 / DATA1 в HEX
        char hexBuf[8];
        snprintf(hexBuf, sizeof(hexBuf), "0x%02X", data0);
        items[6] += hexBuf;
        snprintf(hexBuf, sizeof(hexBuf), "0x%02X", data1);
        items[7] += hexBuf;

        // 6. Сектора Flash по 1 КБ (0x08000000 - 0x08003FFF)
        for (int i = 0; i < 16; i++) {
            uint32_t startAddr = 0x08000000 + (i * 0x400);
            uint32_t endAddr   = startAddr + 0x3FF;
            char addrBuf[32];
            snprintf(addrBuf, sizeof(addrBuf), "Flash 0x%08X-0x%08X: ", startAddr, endAddr);

            items[8 + i] = addrBuf;
            // В WRPR: 1 = запись разрешена (writable), 0 = защита от записи (readonly)
            items[8 + i] += (wrpr & (1 << i)) ? states[3] : states[2];
        }

        // Склеиваем всё в одну строку с переносами
        String result;
        for (int i = 0; i < 24; i++) {
            result += items[i] + "\n";
        }
        return result;
    }

    static bool ReadOptionBytes(uint32_t ob[4]) {
        String funcName = "ReadOptionBytes";
        ResetInternalProgrammingState(&_swio);
        if (!prepareDeviceToCommunication()){
            Serial.printf("Failed to read ReadOptionBytes. Not ready to recieve commands");
            return false;
        }

        int err = 0;
        {
            CritialSection lock;
            if (!wakeUpSWIO()) {
                lock.unlock();
                Serial.printf("Failed to read option bytes: wake up SWIO failed");
                return false;
            }
            err |= ReadWord(&_swio, 0x1FFFF800, &ob[0]); // [15:0]=RDPR, [31:16]=USER
            err |= ReadWord(&_swio, 0x1FFFF804, &ob[1]); // [15:0]=DATA0, [31:16]=DATA1
            err |= ReadWord(&_swio, 0x1FFFF808, &ob[2]); // WRPR0, WRPR1
            err |= ReadWord(&_swio, 0x1FFFF80C, &ob[3]); // WRPR2, WRPR3
        }

        return (err == 0);
    }

    static bool WriteOptionBytes(uint8_t user_byte, uint8_t data0 = 0xFF, uint8_t data1 = 0xFF) {
        int err = 0;
        if (!prepareDeviceToCommunication()){
            Serial.printf("Failed to read WriteOptionBytes. Not ready to recieve commands");
            return false;
        }
        {
            CritialSection lock;
            err|=WriteWord(&_swio, 0x40022004, 0x45670123); // FLASH_KEYR key 1
            err|=WriteWord(&_swio, 0x40022004, 0xCDEF89AB); // FLASH_KEYR key 2
            err|=WriteWord(&_swio, 0x40022008, 0x45670123); // FLASH_OBKEYR key 1
            err|=WriteWord(&_swio, 0x40022008, 0xCDEF89AB); // FLASH_OBKEYR key 2

            err|=WriteWord(&_swio, 0x40022010, (1 << 9) | (1 << 5)); // OPTWRE | OPTER
            err|=WriteWord(&_swio, 0x40022010, (1 << 9) | (1 << 5) | (1 << 6)); // + STRT
        }

        delay(5);
        {
            CritialSection lock;
            err|=WriteWord(&_swio, 0x40022010, (1 << 9) | (1 << 4)); // OPTWRE | OPTPG

            uint32_t word0 = (0x5AA5) | (((uint32_t)((uint8_t)~user_byte) << 8 | user_byte) << 16);
            uint32_t word1 = (((uint32_t)((uint8_t)~data0) << 8 | data0)) | 
                            (((uint32_t)((uint8_t)~data1) << 8 | data1) << 16);

            err|=WriteWord(&_swio, 0x1FFFF800, word0);
            delay(2);
            err|=WriteWord(&_swio, 0x1FFFF804, word1);
            delay(2);
            err|=WriteWord(&_swio, 0x1FFFF808, 0x00FF00FF);
            delay(2);
            err|=WriteWord(&_swio, 0x1FFFF80C, 0x00FF00FF);
            delay(2);
            err|=WriteWord(&_swio, 0x40022010, 0);
        }
        if (err!=0){

            return false;
        }
        return true;
    }


    


    static bool IsFlashUnlocked() {
        uint32_t ctlr = 0;
        if (ReadWord(&_swio, 0x40022010, &ctlr) != 0) {
            return false; // Ошибка чтения по SWIO
        }
        // Проверяем, что сброшены оба бита: LOCK (бит 7) и FLOCK (бит 15)
        //Serial.printf("FLASH_CTLR=0x%08X\n", ctlr);
        return (ctlr & ((1 << 7) | (1 << 15))) == 0;
    }


    static bool reinitSWIO(){
        MCFWriteReg32(&_swio, DMSHDWCFGR, 0x5aa50000 | (1 << 10));
        MCFWriteReg32(&_swio, DMCFGR, 0x5aa50000 | (1 << 10));
        delay(1);
        uint32_t cfg = 0;
        int err = MCFReadReg32(&_swio, DMCFGR, &cfg);
        if (err == 0 && cfg != 0xFFFFFFFF && (cfg >> 16) == 0x5AA5) {
            return true;
        }
        return false;
    }

    static bool wakeUpSWIO(){
        uint32_t status = 0;
        for (int i=0;i<5;i++){
            if (MCFReadReg32(&_swio, DMCFGR, &status) != 0) {
                return false;
            }
            if ((status >> 16) == 0x5AA5){
                return true;
            }
        }
        return false;
    }
    

    static bool _WriteFlash64Block(uint32_t currentAddr, uint8_t* pageBuffer){
        ResetInternalProgrammingState(&_swio);
        String resultStr = "";
        {
            CritialSection lock;
            if (!wakeUpSWIO()) {
                lock.unlock();
                resultStr = "_WriteFlashBlock64. Failed to wake up SWIO";
                Serial.println(resultStr);
                return false;
            }
            if (UnlockFlash(&_swio)){
                lock.unlock();
                resultStr = "_WriteFlashBlock64. Failed unlock flash";
                Serial.println(resultStr);
                return false;
            }
            if (Write64Block(&_swio, currentAddr, pageBuffer) != 0) {
                lock.unlock();
                resultStr = String("Flash memory was not writed correctly addr:")+String(currentAddr, HEX);
                Serial.println(resultStr);
                return false;
            }
        }
        return true;
    }

    static bool _Read64Block(uint32_t currentAddr, uint8_t* pageBuffer){
        ResetInternalProgrammingState(&_swio);
        {
            CritialSection lock;
            if (!wakeUpSWIO()) {
                lock.unlock();
                Serial.printf("Flash memory was not read correctly addr: 0x%X\n", currentAddr);
                return false;
            }
            for (size_t i = 0; i < 64; i += 4) {
                uint32_t readData = 0;
                if (ReadWord(&_swio, currentAddr + i, &readData) != 0) {
                    lock.unlock();
                    //resultStr = String("Flash memory was not readed correctly addr:")+String(currentAddr, HEX)+String("+")+String(i);
                    //Serial.println(resultStr);
                    Serial.printf("Flash memory was not read correctly addr: 0x%X + %u\n", currentAddr, (unsigned)i);
                    return false;
                }
                memcpy(&pageBuffer[i], &readData, sizeof(uint32_t));
            }
        }
        return true;
    }


    static bool _checkSame64Block(uint32_t currentAddr, uint8_t* srcData){
        uint8_t pageReadBuffer[64];
        bool isCheckOk = false;
        for (int readCheckCount=0;readCheckCount<10;readCheckCount++){
            Serial.printf("Flash check block at: 0x%X retry no:%i\n", currentAddr, readCheckCount);
            if (!_Read64Block(currentAddr, pageReadBuffer)) {
                delay(2*(readCheckCount+1));
                if (!reinitSWIO()){
                    Serial.printf("Flash check block failed to reinit swio at retry:%i\n", readCheckCount);
                }
                continue;
            }
            
            bool blockCheckSuccessfull = true;
            for (size_t i=0; i<64;i++){
                if (srcData[i] != pageReadBuffer[i]) {
                    blockCheckSuccessfull = false;
                    break;
                }
            }
            if (blockCheckSuccessfull) {
                Serial.printf("Flash check block OK at: 0x%X retries:%i\n", currentAddr, readCheckCount);
                isCheckOk = true;
                break;
            }
            delay(1);
        }
        
        return isCheckOk;
    }

    static ProgResult WriteWholeImage(){
        if (firmwareSize==0) return {false, "Firmware size is 0"};
        if (firmwareSize>16*1024) return {false, "Firmware size is too big"};
        if (!wakeUpSWIO()) return {false, "Failed to wake up SWIO"};
        int coreState = getCoreState();
        if (coreState==CORE_STATE_UNKNOWN){
            String resultStr = "Firmware write failed. Core state unknown";
            Serial.println(resultStr);
            return {false, resultStr};
        } else if (coreState == CORE_STATE_RUNNING){
            if (!StopCore()){
                String resultStr = "Firmware write failed. Failed to stop core";
                Serial.println(resultStr);
                return {false, resultStr};
            }
        }

        Serial.printf("\nFirmware detected. Trying to write:%i", firmwareSize);

        const uint32_t baseAddr = 0x08000000;

        uint8_t pageBuffer[64];
        String resultString = "Flash memory write complete successfull";
        // 3. Цикл записи по 64 байта
        bool wholeFirmwareWriteComplete = true;
        for (size_t offset = 0; offset < firmwareSize; offset += 64) {
            memset(pageBuffer, 0xFF, sizeof(pageBuffer));
            size_t chunk = (firmwareSize - offset >= 64) ? 64 : (firmwareSize - offset);
            memcpy(pageBuffer, firmwareData + offset, chunk);
            uint32_t currentAddr = baseAddr + offset;
            
            //1. Проверим что данные уже были записаны изначально правильно
            if (!_checkSame64Block(currentAddr, pageBuffer)){
                //2. Видимо данные отличаются... запишем новый блок
                if (!_WriteFlash64Block(currentAddr, pageBuffer)){
                    resultString = String("Flash memory was not writed correctly addr:")+String(currentAddr, HEX);
                    wholeFirmwareWriteComplete = false;
                    Serial.println(resultString);
                    break;
                } else {
                    Serial.printf("Flash memory write complete at: 0x%X\n", currentAddr);
                }
                delay(1);
                if (!_checkSame64Block(currentAddr,pageBuffer)){
                    resultString = String("Flash memory after write was not readed correctly addr:")+String(currentAddr, HEX)+String("\n");
                    wholeFirmwareWriteComplete = false;
                    Serial.println(resultString);
                    break;
                } else {
                    Serial.printf("Flash memory read check complete at: 0x%X\n", currentAddr);
                }

            } else {
                Serial.printf("Flash memory already writed same data at: 0x%X\n", currentAddr);
            }
        }
        firmwareSize = 0;
        Serial.println(resultString);
        return {wholeFirmwareWriteComplete, resultString};
    }

    

    
   
};


struct KConsoleCommand {
    String name;
    std::vector<String> args; // Массив всех аргументов, разделённых пробелами
    bool isValid() const { return name.length() > 0; }
};

class KConsole {
private:
    static constexpr size_t MAX_LEN = 64;
    static inline char rxBuffer[MAX_LEN] = {0};
    static inline size_t rxIndex = 0;

public:
    static KConsoleCommand readCommand(bool echo = true) {
        while (Serial.available() > 0) {
            char c = Serial.read();

            // 1. Обработка Enter (\n или \r)
            if (c == '\n' || c == '\r') {
                if (rxIndex > 0) {
                    if (echo) Serial.println(); // Переводим строку в терминале
                    rxBuffer[rxIndex] = '\0';
                    rxIndex = 0;
                    return parseLine(rxBuffer);
                }
            } 
            // 2. Обработка Backspace (код 8 '\b' или 127 DEL)
            else if (c == '\b' || c == 127) {
                if (rxIndex > 0) {
                    rxIndex--;
                    if (echo) Serial.print("\b \b"); // Стираем символ в терминале (назад -> пробел -> назад)
                }
            } 
            // 3. Обычные печатные символы (от пробела 32 и выше)
            else if (c >= 32 && rxIndex < MAX_LEN - 1) {
                rxBuffer[rxIndex++] = c;
                if (echo) Serial.print(c); // Сразу возвращаем символ обратно в консоль!
            }
        }
        return {"", {}};
    }

private:
    static KConsoleCommand parseLine(char* line) {
        KConsoleCommand res;
        char* token = strtok(line, " \t");
        if (token != nullptr) {
            res.name = String(token);
            while ((token = strtok(nullptr, " \t")) != nullptr) {
                res.args.push_back(String(token));
            }
        }
        return res;
    }
};
