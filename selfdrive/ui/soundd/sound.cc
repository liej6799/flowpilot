#include "selfdrive/ui/soundd/sound.h"

#include <cmath>
#ifdef __ANDROID__
#include <android/log.h>
#endif

#include <QAudio>
#include <QAudioDeviceInfo>
#include <QDebug>

#include "cereal/messaging/messaging.h"
#include "common/util.h"

// TODO: detect when we can't play sounds
// TODO: detect when we can't display the UI

Sound::Sound(QObject *parent) : sm({"controlsState", "microphone", "carState"}) {
  qInfo() << "default audio device: " << QAudioDeviceInfo::defaultOutputDevice().deviceName();
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "flowpilot_soundd", "default audio device: %s",
                      QAudioDeviceInfo::defaultOutputDevice().deviceName().toUtf8().constData());
  const QString sound_dir = "../assets/sounds/";
  const float min_vol = 0.5f;
#else
  const QString sound_dir = "../../assets/sounds/";
#endif

  for (auto &[alert, fn, loops] : sound_list) {
    QSoundEffect *s = new QSoundEffect(this);
    QObject::connect(s, &QSoundEffect::statusChanged, [=]() {
#ifdef __ANDROID__
      if (s->status() == QSoundEffect::Error) {
        __android_log_print(ANDROID_LOG_WARN, "flowpilot_soundd", "QSoundEffect error loading %s",
                            fn.toUtf8().constData());
      }
#else
      assert(s->status() != QSoundEffect::Error);
#endif
    });
    s->setSource(QUrl::fromLocalFile(sound_dir + fn));
#ifdef __ANDROID__
    s->setVolume(min_vol);
#endif
    sounds[alert] = {s, loops};
  }

#ifdef __ANDROID__
  QObject::connect(uiState(), &UIState::offroadTransition, this, [this](bool offroad) {
    if (offroad) {
      current_alert = {};
      for (auto &[s, loops] : sounds) {
        s->stop();
      }
    }
  });
#endif

  QTimer *timer = new QTimer(this);
  QObject::connect(timer, &QTimer::timeout, this, &Sound::update);
  timer->start(1000 / UI_FREQ);
}

void Sound::update() {
#ifdef __ANDROID__
  if (!uiState()->scene.started) {
    return;
  }
#endif
  sm.update(0);

  #ifdef QCOM2
  // scale volume using ambient noise level
  if (sm.updated("microphone")) {
    float volume = util::map_val(sm["microphone"].getMicrophone().getFilteredSoundPressureWeightedDb(), 30.f, 60.f, 0.f, 1.f);
    volume = QAudio::convertVolume(volume, QAudio::LogarithmicVolumeScale, QAudio::LinearVolumeScale);
    // set volume on changes
    if (std::exchange(current_volume, std::nearbyint(volume * 10)) != current_volume) {
      Hardware::set_volume(volume);
    }
  }
  #else
  if (sm.updated("carState")) {
    float volume = util::map_val(sm["carState"].getCarState().getVEgo(), 11.f, 20.f, 0.f, 1.0f);
    volume = QAudio::convertVolume(volume, QAudio::LogarithmicVolumeScale, QAudio::LinearVolumeScale);
#ifdef __ANDROID__
    volume = util::map_val(volume, 0.f, 1.f, 0.5f, 1.0f);
#else
    volume = util::map_val(volume, 0.f, 1.f, Hardware::MIN_VOLUME, Hardware::MAX_VOLUME);
#endif
    for (auto &[s, loops] : sounds) {
      s->setVolume(std::round(100 * volume) / 100);
    }
  }
  #endif
  setAlert(Alert::get(sm, 0));
}

void Sound::setAlert(const Alert &alert) {
  if (!current_alert.equal(alert)) {
    current_alert = alert;
    // stop sounds
    for (auto &[s, loops] : sounds) {
      // Only stop repeating sounds
      if (s->loopsRemaining() > 1 || s->loopsRemaining() == QSoundEffect::Infinite) {
        s->stop();
      }
    }

    // play sound
    if (alert.sound != AudibleAlert::NONE) {
      auto &[s, loops] = sounds[alert.sound];
      s->setLoopCount(loops);
      s->play();
#ifdef __ANDROID__
      __android_log_print(ANDROID_LOG_INFO, "flowpilot_soundd", "play sound=%d loops=%d status=%d vol=%.2f",
                          static_cast<int>(alert.sound), loops, static_cast<int>(s->status()), s->volume());
#endif
    }
  }
}
