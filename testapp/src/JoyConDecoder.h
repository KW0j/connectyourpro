#pragma once
#include "InputTuning.h"
#include <vector>
#include <utility>
#include <cstdint>
#include <string>
#include <Windows.h>
#include <ViGEm/Client.h>

enum class JoyConSide { Left, Right };
enum class JoyConOrientation { Upright, Sideways };
enum class GyroSource { Both, Left, Right };
enum class GyroMode { DS4Raw, DS4SwitchEmu, DsuUdp };
enum class MotionProfile { Raw, SwitchEmu };

// Switch 2 Power Info: bits 2..5 carry a gauge step, 10..15 are reserved.
inline int Switch2BatteryLevel(uint8_t powerInfo) {
    const int level = (powerInfo >> 2) & 0x0F;
    return level <= 9 ? level : -1;
}

Sticks ReadSticks(const uint8_t* data, bool classic);
void SetSticks(XUSB_REPORT& r, const Sticks& sticks);
void SetSticks(DS4_REPORT_EX& r, const Sticks& sticks);

struct StickData {
    int16_t x;
    int16_t y;
    BYTE rx;
    BYTE ry;
};

struct MotionData {
    SHORT gyroX, gyroY, gyroZ;
    SHORT accelX, accelY, accelZ;
};

struct StickCalibration {
    int centerX = 2048;
    int centerY = 2048;
    int minX = 0;
    int maxX = 4095;
    int minY = 0;
    int maxY = 4095;
};

struct CalibrationProfile {
    std::string name;
    StickCalibration leftStick;
    StickCalibration rightStick;
};

void LoadCalibrationProfiles(const std::string& path);
void SaveCalibrationProfiles(const std::string& path);
void ExtractRawStick(const std::vector<uint8_t>& buffer, bool isLeft, int& outX, int& outY);
const std::vector<CalibrationProfile>& GetCalibrationProfiles();
void AddCalibrationProfile(const CalibrationProfile& profile);
void DeleteCalibrationProfile(int index);
int GetActiveCalibrationIndex();
void SetActiveCalibrationIndex(int index);
const CalibrationProfile& GetActiveCalibration();

DS4_REPORT_EX GenerateDS4Report(const std::vector<uint8_t>& buffer, JoyConSide side, JoyConOrientation orientation, MotionProfile profile = MotionProfile::Raw);
DS4_REPORT_EX GenerateDualJoyConDS4Report(const std::vector<uint8_t>& leftBuffer, const std::vector<uint8_t>& rightBuffer, GyroSource gyroSource, MotionProfile profile = MotionProfile::Raw);
DS4_REPORT_EX GenerateProControllerReport(const std::vector<uint8_t>& buffer, MotionProfile profile = MotionProfile::Raw, const Sticks* sticks = nullptr);
DS4_REPORT_EX GenerateNSOGCReport(const std::vector<uint8_t>& buffer);
DS4_REPORT_EX GenerateSwitch2ProReport(const std::vector<uint8_t>& buffer, MotionProfile profile = MotionProfile::Raw, const Sticks* sticks = nullptr);
XUSB_REPORT   GenerateSwitch2ProXboxReport(const std::vector<uint8_t>& buffer, const Sticks* sticks = nullptr);
// Decodes Nintendo 0x30 full-report format (used with WinUSB raw access)
XUSB_REPORT   GenerateProControllerXboxReport(const std::vector<uint8_t>& buffer, const Sticks* sticks = nullptr);
uint32_t ExtractButtonState(const std::vector<uint8_t>& buffer);
std::pair<int16_t, int16_t> GetRawOpticalMouse(const std::vector<uint8_t>& buffer);
StickData DecodeJoystick(const std::vector<uint8_t>& buffer, JoyConSide side, JoyConOrientation orientation);
MotionData DecodeMotion(const std::vector<uint8_t>& buffer);
MotionData DecodeMotionRaw(const std::vector<uint8_t>& buffer);
MotionData TransformMotion(MotionData raw, MotionProfile profile, JoyConSide side = JoyConSide::Right);
