// Host SDK: starting a Switch 2 Pro Controller over USB (sdk/motionsw2.cpp).
#pragma once

// Finds the controller's vendor interface, reads its gyro bias and sends the start-up commands. Returns a session
// to keep open while its HID reports are read (report 0x05, 64 bytes), or nullptr.
void* sw2_start(float gyroBiasRad[3]);
void sw2_stop(void* session);
