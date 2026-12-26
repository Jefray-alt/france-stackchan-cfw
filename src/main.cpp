#include <M5Unified.h>
#ifdef MASCOT_PLAYGROUND
#include "MascotPlayground.h"
MascotPlayground playground;
#else
#include "RobotController.h"
#if __has_include("LocalConfig.h")
#include "LocalConfig.h"
#endif
RobotController robot;
#endif

void setup()
{
  auto config = M5.config();
#ifdef MASCOT_PLAYGROUND
  config.internal_mic = false;
  config.internal_spk = false;
#endif
  M5.begin(config);

  Serial.begin(115200);

#ifdef MASCOT_PLAYGROUND
  playground.begin();
#else
#ifdef ROBOT_WAKE_WORD
  robot.begin(ROBOT_WAKE_WORD);
#else
  robot.begin();
#endif
  Serial.println("Robot initialized");
#endif
}

void loop()
{
  M5.update();

#ifdef MASCOT_PLAYGROUND
  playground.update();
#else
  robot.update();
#endif

  delay(10);
}
