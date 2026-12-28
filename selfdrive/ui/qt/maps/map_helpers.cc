#include "selfdrive/ui/qt/maps/map_helpers.h"

#include <algorithm>
#include <string>
#include <utility>

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include "common/params.h"
#include "system/hardware/hw.h"
#include "selfdrive/ui/qt/api.h"

QString get_mapbox_token() {
  if (!MAPBOX_TOKEN.isEmpty()) {
    return MAPBOX_TOKEN;
  }
  QString param_token = QString::fromStdString(Params().get("MapboxToken")).trimmed();
  if (!param_token.isEmpty()) {
    return param_token;
  }
#ifdef __ANDROID__
  return "";
#else
  // Valid for 4 weeks since we can't swap tokens on the fly
  return CommaApi::create_jwt({}, 4 * 7 * 24 * 3600);
#endif
}

bool has_mapbox_token() {
  return !get_mapbox_token().isEmpty();
}

QString get_fallback_map_style_json() {
  // Clean dark-mode GL v8 raster style (Esri Dark Gray Canvas + Reference labels)
  // compatible with Qt 5.15.2 Mapbox GL Native without requiring a Mapbox API key.
  return QStringLiteral(R"({
    "version": 8,
    "name": "Flowpilot Dark",
    "sources": {
      "dark-tiles": {
        "type": "raster",
        "tiles": [
          "https://server.arcgisonline.com/ArcGIS/rest/services/Canvas/World_Dark_Gray_Base/MapServer/tile/{z}/{y}/{x}"
        ],
        "tileSize": 256,
        "maxzoom": 16
      },
      "dark-labels-tiles": {
        "type": "raster",
        "tiles": [
          "https://server.arcgisonline.com/ArcGIS/rest/services/Canvas/World_Dark_Gray_Reference/MapServer/tile/{z}/{y}/{x}"
        ],
        "tileSize": 256,
        "maxzoom": 16
      }
    },
    "layers": [
      {
        "id": "background",
        "type": "background",
        "paint": { "background-color": "#1e2026" }
      },
      {
        "id": "dark-basemap",
        "type": "raster",
        "source": "dark-tiles",
        "minzoom": 0,
        "maxzoom": 22
      },
      {
        "id": "dark-labels",
        "type": "raster",
        "source": "dark-labels-tiles",
        "minzoom": 0,
        "maxzoom": 22
      }
    ]
  })");
}

QMapboxGLSettings get_mapbox_settings() {
  QMapboxGLSettings settings;

#ifdef __ANDROID__
  // MapWindow shares the Qt QOpenGLWidget context with AnnotatedCameraWidget
  settings.setContextMode(QMapboxGLSettings::SharedGLContext);

  QString cache_dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  if (cache_dir.isEmpty()) {
    cache_dir = "/data/user/0/ai.flow.android/cache";
  }
  QDir().mkpath(cache_dir);
  settings.setCacheDatabasePath(cache_dir + "/mbgl-cache-navd.db");
  settings.setCacheDatabaseMaximumSize(50 * 1024 * 1024);

  QString token = get_mapbox_token();
  if (!token.isEmpty()) {
    settings.setApiBaseUrl(util::getenv("MAPS_HOST", "https://api.mapbox.com").c_str());
    settings.setAccessToken(token);
  } else {
    settings.setApiBaseUrl("https://api.mapbox.com");
    settings.setAccessToken("");
  }
#else
  if (!Hardware::PC()) {
    settings.setCacheDatabasePath(MAPS_CACHE_PATH);
  }
  settings.setApiBaseUrl(MAPS_HOST);
  settings.setAccessToken(get_mapbox_token());
#endif

  return settings;
}

QGeoCoordinate to_QGeoCoordinate(const QMapbox::Coordinate &in) {
  return QGeoCoordinate(in.first, in.second);
}

QMapbox::CoordinatesCollections model_to_collection(
  const cereal::LiveLocationKalman::Measurement::Reader &calibratedOrientationECEF,
  const cereal::LiveLocationKalman::Measurement::Reader &positionECEF,
  const cereal::XYZTData::Reader &line){

  Eigen::Vector3d ecef(positionECEF.getValue()[0], positionECEF.getValue()[1], positionECEF.getValue()[2]);
  Eigen::Vector3d orient(calibratedOrientationECEF.getValue()[0], calibratedOrientationECEF.getValue()[1], calibratedOrientationECEF.getValue()[2]);
  Eigen::Matrix3d ecef_from_local = euler2rot(orient);

  QMapbox::Coordinates coordinates;
  auto x = line.getX();
  auto y = line.getY();
  auto z = line.getZ();
  for (int i = 0; i < x.size(); i++) {
    Eigen::Vector3d point_ecef = ecef_from_local * Eigen::Vector3d(x[i], y[i], z[i]) + ecef;
    Geodetic point_geodetic = ecef2geodetic((ECEF){.x = point_ecef[0], .y = point_ecef[1], .z = point_ecef[2]});
    coordinates.push_back({point_geodetic.lat, point_geodetic.lon});
  }

  return {QMapbox::CoordinatesCollection{coordinates}};
}

QMapbox::CoordinatesCollections coordinate_to_collection(const QMapbox::Coordinate &c) {
  QMapbox::Coordinates coordinates{c};
  return {QMapbox::CoordinatesCollection{coordinates}};
}

QMapbox::CoordinatesCollections capnp_coordinate_list_to_collection(const capnp::List<cereal::NavRoute::Coordinate>::Reader& coordinate_list) {
  QMapbox::Coordinates coordinates;
  for (auto const &c: coordinate_list) {
    coordinates.push_back({c.getLatitude(), c.getLongitude()});
  }
  return {QMapbox::CoordinatesCollection{coordinates}};
}

QMapbox::CoordinatesCollections coordinate_list_to_collection(const QList<QGeoCoordinate> &coordinate_list) {
  QMapbox::Coordinates coordinates;
  for (auto &c : coordinate_list) {
    coordinates.push_back({c.latitude(), c.longitude()});
  }
  return {QMapbox::CoordinatesCollection{coordinates}};
}

QList<QGeoCoordinate> polyline_to_coordinate_list(const QString &polylineString) {
  QList<QGeoCoordinate> path;
  if (polylineString.isEmpty())
      return path;

  QByteArray data = polylineString.toLatin1();

  bool parsingLatitude = true;

  int shift = 0;
  int value = 0;

  QGeoCoordinate coord(0, 0);

  for (int i = 0; i < data.length(); ++i) {
      unsigned char c = data.at(i) - 63;

      value |= (c & 0x1f) << shift;
      shift += 5;

      // another chunk
      if (c & 0x20)
          continue;

      int diff = (value & 1) ? ~(value >> 1) : (value >> 1);

      if (parsingLatitude) {
          coord.setLatitude(coord.latitude() + (double)diff/1e6);
      } else {
          coord.setLongitude(coord.longitude() + (double)diff/1e6);
          path.append(coord);
      }

      parsingLatitude = !parsingLatitude;

      value = 0;
      shift = 0;
  }

  return path;
}

std::optional<QMapbox::Coordinate> coordinate_from_param(const std::string &param) {
  QString json_str = QString::fromStdString(Params().get(param));
  if (json_str.isEmpty()) return {};

  QJsonDocument doc = QJsonDocument::fromJson(json_str.toUtf8());
  if (doc.isNull()) return {};

  QJsonObject json = doc.object();
  if (json["latitude"].isDouble() && json["longitude"].isDouble()) {
    QMapbox::Coordinate coord(json["latitude"].toDouble(), json["longitude"].toDouble());
    return coord;
  } else {
    return {};
  }
}

// return {distance, unit}
std::pair<QString, QString> map_format_distance(float d, bool is_metric) {
  auto round_distance = [](float d) -> float {
    return (d > 10) ? std::nearbyint(d) : std::nearbyint(d * 10) / 10.0;
  };

  d = std::max(d, 0.0f);
  if (is_metric) {
    return (d > 500) ? std::pair{QString::number(round_distance(d / 1000)), QObject::tr("km")}
                     : std::pair{QString::number(50 * std::nearbyint(d / 50)), QObject::tr("m")};
  } else {
    float feet = d * METER_TO_FOOT;
    return (feet > 500) ? std::pair{QString::number(round_distance(d * METER_TO_MILE)), QObject::tr("mi")}
                        : std::pair{QString::number(50 * std::nearbyint(d / 50)), QObject::tr("ft")};
  }
}

double angle_difference(double angle1, double angle2) {
  double diff = fmod(angle2 - angle1 + 180.0, 360.0) - 180.0;
  return diff < -180.0 ? diff + 360.0 : diff;
}
