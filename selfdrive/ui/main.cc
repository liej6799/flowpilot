#include <sys/resource.h>
#ifdef __ANDROID__
#include <unistd.h>
#include <android/log.h>
#include <QtAndroidExtras/QtAndroid>
#include <QtAndroidExtras/QAndroidJniObject>
#endif

#include <QApplication>
#include <QDir>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QTranslator>

#include "system/hardware/hw.h"
#include "selfdrive/ui/qt/qt_window.h"
#include "selfdrive/ui/qt/util.h"
#include "selfdrive/ui/qt/window.h"
#ifdef __ANDROID__
#include "selfdrive/ui/soundd/sound.h"
#endif

int main(int argc, char *argv[]) {
#ifdef __ANDROID__
  // Change working directory to extracted selfdrive/ui so LegacyPilot's relative
  // "../assets/..." and "translations/..." paths work without modifying any UI code.
  const char *ui_dir = getenv("FLOWPILOT_UI_DIR");
  if (!ui_dir || !ui_dir[0]) {
    ui_dir = "/data/user/0/ai.flow.android/files/selfdrive/ui";
  }
  if (chdir(ui_dir) != 0) {
    __android_log_print(ANDROID_LOG_WARN, "flowpilot_ui", "chdir(%s) failed", ui_dir);
  }
  // Point Qt5Network's OpenSSL loader to our bundled OpenSSL 1.1.1 libs (libssl1.1.so / libcrypto1.1.so).
  setenv("ANDROID_OPENSSL_SUFFIX", "1.1", 1);
  // Scale LegacyPilot's 2160x1080 pixel layout proportionally to fit the Android landscape screen
  QCoreApplication::setAttribute(Qt::AA_DisableHighDpiScaling);
  if (!getenv("QT_SCALE_FACTOR")) {
    QAndroidJniObject activity = QtAndroid::androidActivity();
    if (activity.isValid()) {
      QAndroidJniObject res = activity.callObjectMethod("getResources", "()Landroid/content/res/Resources;");
      QAndroidJniObject dm = res.callObjectMethod("getDisplayMetrics", "()Landroid/util/DisplayMetrics;");
      if (dm.isValid()) {
        int w = dm.getField<jint>("widthPixels");
        int h = dm.getField<jint>("heightPixels");
        int short_side = std::min(w, h);
        int long_side = std::max(w, h);
        if (short_side > 0 && long_side > 0) {
          float scale = std::min((float)short_side / 1080.0f, (float)long_side / 2160.0f);
          if (scale > 0.2f && scale < 4.0f) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%.4f", scale);
            setenv("QT_SCALE_FACTOR", buf, 1);
            __android_log_print(ANDROID_LOG_INFO, "flowpilot_ui",
                                "Android screen %dx%d -> QT_SCALE_FACTOR=%s", long_side, short_side, buf);
          }
        }
      }
    }
  }
#else
  setpriority(PRIO_PROCESS, 0, -20);
#endif

  qInstallMessageHandler(swagLogMessageHandler);
  initApp(argc, argv);

  if (Hardware::EON()) {
    QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
    ssl.setCaCertificates(QSslCertificate::fromPath("/usr/etc/tls/cert.pem"));
    QSslConfiguration::setDefaultConfiguration(ssl);
  }
#ifdef __ANDROID__
  {
    QList<QSslCertificate> certs;
    for (const QString &ca_dir : {QStringLiteral("/apex/com.android.conscrypt/cacerts"),
                                  QStringLiteral("/system/etc/security/cacerts")}) {
      QDir dir(ca_dir);
      if (!dir.exists()) continue;
      for (const QString &entry : dir.entryList(QDir::Files)) {
        certs.append(QSslCertificate::fromPath(dir.filePath(entry), QSsl::Pem));
      }
      if (!certs.isEmpty()) break;
    }
    if (!certs.isEmpty()) {
      QSslConfiguration ssl = QSslConfiguration::defaultConfiguration();
      ssl.setCaCertificates(certs);
      QSslConfiguration::setDefaultConfiguration(ssl);
      __android_log_print(ANDROID_LOG_INFO, "flowpilot_ui", "Loaded %d Android CA certificates for Qt5Network", certs.size());
    }
  }
#endif

  QTranslator translator;
  QString translation_file = QString::fromStdString(Params().get("LanguageSetting"));
  if (!translator.load(translation_file, "translations") && translation_file.length()) {
    qCritical() << "Failed to load translation file:" << translation_file;
  }

  QApplication a(argc, argv);
  a.installTranslator(&translator);

  MainWindow w;
  setMainWindow(&w);
  a.installEventFilter(&w);
#ifdef __ANDROID__
  Sound sound;
#endif
  return a.exec();
}
