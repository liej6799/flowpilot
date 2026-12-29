#include "map_settings.h"

#include <utility>

#include <QApplication>
#include <QDebug>
#ifdef __ANDROID__
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QUrlQuery>
#include "selfdrive/ui/qt/maps/map_helpers.h"
#include "selfdrive/ui/qt/widgets/input.h"
#endif

#include "common/util.h"
#include "selfdrive/ui/qt/request_repeater.h"
#include "selfdrive/ui/qt/widgets/scrollview.h"

MapSettings::MapSettings(bool closeable, QWidget *parent) : QFrame(parent) {
  setContentsMargins(0, 0, 0, 0);
  setAttribute(Qt::WA_NoMousePropagation);

  auto *frame = new QVBoxLayout(this);
  frame->setContentsMargins(40, 40, 40, 0);
  frame->setSpacing(0);

  auto *heading_frame = new QHBoxLayout;
  heading_frame->setContentsMargins(0, 0, 0, 0);
  heading_frame->setSpacing(32);
  {
    if (closeable) {
      auto *close_btn = new QPushButton("←");
      close_btn->setStyleSheet(R"(
        QPushButton {
          color: #FFFFFF;
          font-size: 100px;
          padding-bottom: 8px;
          border 1px grey solid;
          border-radius: 70px;
          background-color: #292929;
          font-weight: 500;
        }
        QPushButton:pressed {
          background-color: #3B3B3B;
        }
      )");
      close_btn->setFixedSize(140, 140);
      QObject::connect(close_btn, &QPushButton::clicked, [=]() { emit closeSettings(); });
      // TODO: read map_on_left from ui state
      heading_frame->addWidget(close_btn);
    }

    auto *heading = new QVBoxLayout;
    heading->setContentsMargins(0, 0, 0, 0);
    heading->setSpacing(16);
    {
      auto *title = new QLabel(tr("NAVIGATION"), this);
      title->setStyleSheet("color: #FFFFFF; font-size: 54px; font-weight: 600;");
      heading->addWidget(title);

#ifdef __ANDROID__
      auto *subtitle = new QLabel(tr("Search or tap a saved destination"), this);
#else
      auto *subtitle = new QLabel(tr("Manage at connect.comma.ai"), this);
#endif
      subtitle->setStyleSheet("color: #A0A0A0; font-size: 40px; font-weight: 300;");
      heading->addWidget(subtitle);
    }
    heading_frame->addLayout(heading, 1);

#ifdef __ANDROID__
    auto *search_btn = new QPushButton(tr("Search"), this);
    search_btn->setStyleSheet(R"(
      QPushButton {
        color: #FFFFFF;
        font-size: 44px;
        font-weight: 600;
        padding: 0 36px;
        border-radius: 16px;
        background-color: #364DEF;
      }
      QPushButton:pressed {
        background-color: #2A3CC7;
      }
    )");
    search_btn->setFixedHeight(104);
    QObject::connect(search_btn, &QPushButton::clicked, this, [this]() { searchDestination(); });
    heading_frame->addWidget(search_btn);
#endif
  }
  frame->addLayout(heading_frame);
  frame->addSpacing(32);

  current_widget = new DestinationWidget(this);
  QObject::connect(current_widget, &DestinationWidget::actionClicked, [=]() {
    if (current_destination.empty()) return;
    params.remove("NavDestination");
    updateCurrentRoute();
  });
  frame->addWidget(current_widget);
  frame->addSpacing(32);

  QWidget *destinations_container = new QWidget(this);
  destinations_layout = new QVBoxLayout(destinations_container);
  destinations_layout->setContentsMargins(0, 32, 0, 32);
  destinations_layout->setSpacing(20);
  destinations_layout->addWidget(home_widget = new DestinationWidget(this));
  destinations_layout->addWidget(work_widget = new DestinationWidget(this));
  QObject::connect(home_widget, &DestinationWidget::navigateTo, this, &MapSettings::navigateTo);
  QObject::connect(work_widget, &DestinationWidget::navigateTo, this, &MapSettings::navigateTo);
#ifdef __ANDROID__
  QObject::connect(home_widget, &DestinationWidget::unsetClicked, this, [this]() { searchDestination(NAV_FAVORITE_LABEL_HOME); });
  QObject::connect(work_widget, &DestinationWidget::unsetClicked, this, [this]() { searchDestination(NAV_FAVORITE_LABEL_WORK); });
#endif
  destinations_layout->addStretch();

  ScrollView *destinations_scroller = new ScrollView(destinations_container, this);
  destinations_scroller->setFrameShape(QFrame::NoFrame);
  frame->addWidget(destinations_scroller);

  setStyleSheet("MapSettings { background-color: #333333; }");

  QObject::connect(NavigationRequest::instance(), &NavigationRequest::locationsUpdated, this, &MapSettings::updateLocations);
  QObject::connect(NavigationRequest::instance(), &NavigationRequest::nextDestinationUpdated, this, &MapSettings::updateCurrentRoute);

  current_locations = NavigationRequest::instance()->currentLocations();
}

void MapSettings::showEvent(QShowEvent *event) {
  updateCurrentRoute();
}

void MapSettings::updateCurrentRoute() {
  auto dest = QString::fromStdString(params.get("NavDestination"));
  if (dest.size()) {
    QJsonDocument doc = QJsonDocument::fromJson(dest.trimmed().toUtf8());
    if (doc.isNull()) {
      qWarning() << "JSON Parse failed on NavDestination" << dest;
      return;
    }
    current_destination = doc.object();
    current_widget->set(current_destination, true);
  } else {
    current_destination = {};
    current_widget->unset("", true);
  }
  if (isVisible()) refresh();
}

void MapSettings::updateLocations(const QJsonArray &locations) {
  current_locations = locations;
  refresh();
}

void MapSettings::refresh() {
  setUpdatesEnabled(false);

  auto get_w = [this](int i) {
    auto w = i < widgets.size() ? widgets[i] : widgets.emplace_back(new DestinationWidget);
    if (!w->parentWidget()) {
      destinations_layout->insertWidget(destinations_layout->count() - 1, w);
      QObject::connect(w, &DestinationWidget::navigateTo, this, &MapSettings::navigateTo);
    }
    return w;
  };

  home_widget->unset(NAV_FAVORITE_LABEL_HOME);
  work_widget->unset(NAV_FAVORITE_LABEL_WORK);

  int n = 0;
  for (auto location : current_locations) {
    DestinationWidget *w = nullptr;
    auto dest = location.toObject();
    if (dest["save_type"].toString() == NAV_TYPE_FAVORITE) {
      auto label = dest["label"].toString();
      if (label == NAV_FAVORITE_LABEL_HOME) w = home_widget;
      if (label == NAV_FAVORITE_LABEL_WORK) w = work_widget;
    }
    w = w ? w : get_w(n++);
    w->set(dest, false);
    bool is_current = (dest == current_destination);
#ifdef __ANDROID__
    if (!is_current && !current_destination.isEmpty()) {
      is_current = (dest["place_name"].toString() == current_destination["place_name"].toString() &&
                    qFuzzyCompare(dest["latitude"].toDouble(), current_destination["latitude"].toDouble()) &&
                    qFuzzyCompare(dest["longitude"].toDouble(), current_destination["longitude"].toDouble()));
    }
#endif
    w->setVisible(!is_current);
  }
  for (; n < widgets.size(); ++n) widgets[n]->setVisible(false);

  setUpdatesEnabled(true);
}

void MapSettings::navigateTo(const QJsonObject &place) {
  QJsonDocument doc(place);
  params.put("NavDestination", doc.toJson().toStdString());
  updateCurrentRoute();
  emit closeSettings();
}

#ifdef __ANDROID__
void MapSettings::searchDestination(const QString &favorite_label) {
  QString prompt = tr("Search destination");
  QString sub = tr("Enter an address, place, or city");
  if (favorite_label == NAV_FAVORITE_LABEL_HOME) {
    prompt = tr("Set Home location");
  } else if (favorite_label == NAV_FAVORITE_LABEL_WORK) {
    prompt = tr("Set Work location");
  }

  QString query = InputDialog::getText(prompt, this, sub, false, 2).trimmed();
  if (query.isEmpty()) return;

  static QNetworkAccessManager *nam = new QNetworkAccessManager(qApp);
  QString token = get_mapbox_token();
  bool use_mapbox = !token.isEmpty();

  QUrl url;
  QUrlQuery q;
  auto last_pos = coordinate_from_param("LastGPSPosition");
  if (use_mapbox) {
    // Use Mapbox Search Box API v1 (/forward) for full POI + address search (up to 10 results)
    url = QUrl("https://api.mapbox.com/search/searchbox/v1/forward");
    q.addQueryItem("q", query);
    q.addQueryItem("access_token", token);
    q.addQueryItem("limit", "10");
    if (last_pos) {
      q.addQueryItem("proximity", QString("%1,%2").arg(last_pos->second, 0, 'f', 5).arg(last_pos->first, 0, 'f', 5));
    } else {
      q.addQueryItem("proximity", "ip");
    }
  } else {
    url = QUrl("https://nominatim.openstreetmap.org/search");
    q.addQueryItem("format", "json");
    q.addQueryItem("addressdetails", "1");
    q.addQueryItem("limit", "8");
    q.addQueryItem("q", query);
    if (last_pos) {
      double d = 0.5;
      q.addQueryItem("viewbox", QString("%1,%2,%3,%4")
        .arg(last_pos->second - d, 0, 'f', 4)
        .arg(last_pos->first + d, 0, 'f', 4)
        .arg(last_pos->second + d, 0, 'f', 4)
        .arg(last_pos->first - d, 0, 'f', 4));
    }
  }
  url.setQuery(q);

  QNetworkRequest req(url);
  req.setHeader(QNetworkRequest::UserAgentHeader, "flowpilot-android/1.0");
  req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

  QNetworkReply *reply = nam->get(req);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, use_mapbox, favorite_label]() {
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
      qWarning() << "Search request failed:" << reply->errorString();
      ConfirmationDialog::alert(tr("Search failed: %1").arg(reply->errorString()), this);
      return;
    }
    handleGeocodeResponse(reply->readAll(), use_mapbox, favorite_label);
  });
}

void MapSettings::handleGeocodeResponse(const QByteArray &data, bool is_mapbox, const QString &favorite_label) {
  QJsonDocument doc = QJsonDocument::fromJson(data);
  if (doc.isNull()) {
    ConfirmationDialog::alert(tr("Could not parse search results"), this);
    return;
  }

  std::vector<QJsonObject> candidates;
  QStringList labels;

  if (is_mapbox) {
    for (const auto &v : doc.object()["features"].toArray()) {
      QJsonObject f = v.toObject();
      QJsonObject props = f["properties"].toObject();

      // Prefer Search Box v1 road-snapped routable point when available; fall back to geometry.coordinates or v5 center
      double lat = 0.0, lon = 0.0;
      bool has_coords = false;
      QJsonArray routable = props["coordinates"].toObject()["routable_points"].toArray();
      if (!routable.isEmpty()) {
        QJsonObject rp = routable[0].toObject();
        if (rp.contains("latitude") && rp.contains("longitude")) {
          lat = rp["latitude"].toDouble();
          lon = rp["longitude"].toDouble();
          has_coords = true;
        }
      }
      if (!has_coords) {
        QJsonArray geom_coords = f["geometry"].toObject()["coordinates"].toArray();
        if (geom_coords.size() >= 2) {
          lon = geom_coords[0].toDouble();
          lat = geom_coords[1].toDouble();
          has_coords = true;
        } else {
          QJsonArray center = f["center"].toArray();
          if (center.size() >= 2) {
            lon = center[0].toDouble();
            lat = center[1].toDouble();
            has_coords = true;
          }
        }
      }
      if (!has_coords) continue;

      QString place_name = props["name"].toString();
      if (place_name.isEmpty()) place_name = props["name_preferred"].toString();
      if (place_name.isEmpty()) place_name = f["text"].toString();

      QString details = props["full_address"].toString();
      if (details.isEmpty()) details = props["place_formatted"].toString();
      if (details.isEmpty()) details = f["place_name"].toString();
      if (details.startsWith(place_name + ", ")) {
        details = details.mid(place_name.length() + 2);
      }

      QJsonObject obj;
      obj["latitude"] = lat;
      obj["longitude"] = lon;
      obj["place_name"] = place_name.isEmpty() ? details : place_name;
      obj["place_details"] = details;
      candidates.push_back(obj);
      labels.append(details.isEmpty() ? obj["place_name"].toString()
                                      : QString("%1 — %2").arg(obj["place_name"].toString(), details));
    }
  } else {
    for (const auto &v : doc.array()) {
      QJsonObject item = v.toObject();
      bool ok_lat = false, ok_lon = false;
      double lat = item["lat"].toString().toDouble(&ok_lat);
      double lon = item["lon"].toString().toDouble(&ok_lon);
      if (!ok_lat || !ok_lon) continue;

      QString display = item["display_name"].toString();
      QString place_name = item["name"].toString();
      QString details = display;
      if (place_name.isEmpty()) {
        int comma = display.indexOf(',');
        if (comma > 0) {
          place_name = display.left(comma).trimmed();
          details = display.mid(comma + 1).trimmed();
        } else {
          place_name = display;
          details = "";
        }
      } else if (details.startsWith(place_name + ", ")) {
        details = details.mid(place_name.length() + 2);
      }

      QJsonObject obj;
      obj["latitude"] = lat;
      obj["longitude"] = lon;
      obj["place_name"] = place_name;
      obj["place_details"] = details;
      candidates.push_back(obj);
      labels.append(details.isEmpty() ? place_name : QString("%1 — %2").arg(place_name, details));
    }
  }

  if (candidates.empty()) {
    ConfirmationDialog::alert(tr("No matching places found"), this);
    return;
  }

  QString choice = MultiOptionDialog::getSelection(tr("Select destination"), labels, "", this);
  int idx = labels.indexOf(choice);
  if (idx < 0 || idx >= static_cast<int>(candidates.size())) {
    return;
  }

  QJsonObject selected = candidates[idx];
  NavigationRequest::instance()->saveLocalLocation(selected, favorite_label);
  if (favorite_label.isEmpty()) {
    navigateTo(selected);
  }
}
#endif

DestinationWidget::DestinationWidget(QWidget *parent) : QPushButton(parent) {
  setContentsMargins(0, 0, 0, 0);

  auto *frame = new QHBoxLayout(this);
  frame->setContentsMargins(32, 24, 32, 24);
  frame->setSpacing(32);

  icon = new QLabel(this);
  icon->setAlignment(Qt::AlignCenter);
  icon->setFixedSize(96, 96);
  icon->setObjectName("icon");
  frame->addWidget(icon);

  auto *inner_frame = new QVBoxLayout;
  inner_frame->setContentsMargins(0, 0, 0, 0);
  inner_frame->setSpacing(0);
  {
    title = new ElidedLabel(this);
    title->setAttribute(Qt::WA_TransparentForMouseEvents);
    inner_frame->addWidget(title);

    subtitle = new ElidedLabel(this);
    subtitle->setAttribute(Qt::WA_TransparentForMouseEvents);
    subtitle->setObjectName("subtitle");
    inner_frame->addWidget(subtitle);
  }
  frame->addLayout(inner_frame, 1);

  action = new QPushButton(this);
  action->setFixedSize(96, 96);
  action->setObjectName("action");
  action->setStyleSheet("font-size: 65px; font-weight: 600;");
  QObject::connect(action, &QPushButton::clicked, this, &QPushButton::clicked);
  QObject::connect(action, &QPushButton::clicked, this,  &DestinationWidget::actionClicked);
  frame->addWidget(action);

  setFixedHeight(164);
  setStyleSheet(R"(
    DestinationWidget { background-color: #202123; border-radius: 10px; }
    QLabel { color: #FFFFFF; font-size: 48px; font-weight: 400; }
    #icon { background-color: #3B4356; border-radius: 48px; }
    #subtitle { color: #9BA0A5; }
    #action { border: none; border-radius: 48px; color: #FFFFFF; padding-bottom: 4px; }

    /* current destination */
    [current="true"] { background-color: #E8E8E8; }
    [current="true"] QLabel { color: #000000; }
    [current="true"] #icon { background-color: #42906B; }
    [current="true"] #subtitle { color: #333333; }
    [current="true"] #action { color: #202123; }

    /* no saved destination */
    [set="false"] QLabel { color: #9BA0A5; }
    [current="true"][set="false"] QLabel { color: #A0000000; }

    /* pressed */
    [current="false"]:pressed { background-color: #18191B; }
    [current="true"] #action:pressed { background-color: #D6D6D6; }
  )");
  QObject::connect(this, &QPushButton::clicked, [this]() {
    if (!dest.isEmpty()) {
      emit navigateTo(dest);
    }
#ifdef __ANDROID__
    else {
      emit unsetClicked();
    }
#endif
  });
}

void DestinationWidget::set(const QJsonObject &destination, bool current) {
  if (dest == destination) return;

  dest = destination;
  setProperty("current", current);
  setProperty("set", true);

  auto icon_pixmap = current ? icons().directions : icons().recent;
  auto title_text = destination["place_name"].toString();
  auto subtitle_text = destination["place_details"].toString();

  if (destination["save_type"] == NAV_TYPE_FAVORITE) {
    if (destination["label"] == NAV_FAVORITE_LABEL_HOME) {
      icon_pixmap = icons().home;
      subtitle_text = title_text + ", " + subtitle_text;
      title_text = tr("Home");
    } else if (destination["label"] == NAV_FAVORITE_LABEL_WORK) {
      icon_pixmap = icons().work;
      subtitle_text = title_text + ", " + subtitle_text;
      title_text = tr("Work");
    } else {
      icon_pixmap = icons().favorite;
    }
  }

  icon->setPixmap(icon_pixmap);

  title->setText(title_text);
  subtitle->setText(subtitle_text);
  subtitle->setVisible(true);

  // TODO: use pixmap
  action->setAttribute(Qt::WA_TransparentForMouseEvents, !current);
  action->setText(current ? "×" : "→");
  action->setVisible(true);

  setStyleSheet(styleSheet());
}

void DestinationWidget::unset(const QString &label, bool current) {
  dest = {};
  setProperty("current", current);
  setProperty("set", false);

  if (label.isEmpty()) {
    icon->setPixmap(icons().directions);
    title->setText(tr("No destination set"));
  } else {
    QString title_text = label == NAV_FAVORITE_LABEL_HOME ? tr("home") : tr("work");
    icon->setPixmap(label == NAV_FAVORITE_LABEL_HOME ? icons().home : icons().work);
    title->setText(tr("No %1 location set").arg(title_text));
  }

  subtitle->setVisible(false);
  action->setVisible(false);

  setStyleSheet(styleSheet());
  setVisible(true);
}

// singleton NavigationRequest

NavigationRequest *NavigationRequest::instance() {
  static NavigationRequest *request = new NavigationRequest(qApp);
  return request;
}

NavigationRequest::NavigationRequest(QObject *parent) : QObject(parent) {
#ifdef __ANDROID__
  auto param_watcher = new ParamWatcher(this);
  QObject::connect(param_watcher, &ParamWatcher::paramChanged, this, &NavigationRequest::nextDestinationUpdated);
  param_watcher->addParam("NavDestination");
  reloadLocalLocations();
#else
  if (auto dongle_id = getDongleId()) {
    {
      // Fetch favorite and recent locations
      QString url = CommaApi::BASE_URL + "/v1/navigation/" + *dongle_id + "/locations";
      RequestRepeater *repeater = new RequestRepeater(this, url, "ApiCache_NavDestinations", 30, true);
      QObject::connect(repeater, &RequestRepeater::requestDone, this, &NavigationRequest::parseLocationsResponse);
    }
    {
      auto param_watcher = new ParamWatcher(this);
      QObject::connect(param_watcher, &ParamWatcher::paramChanged, this, &NavigationRequest::nextDestinationUpdated);

      // Destination set while offline
      QString url = CommaApi::BASE_URL + "/v1/navigation/" + *dongle_id + "/next";
      HttpRequest *deleter = new HttpRequest(this);
      RequestRepeater *repeater = new RequestRepeater(this, url, "", 10, true);
      QObject::connect(repeater, &RequestRepeater::requestDone, [=](const QString &resp, bool success) {
        if (success && resp != "null") {
          if (params.get("NavDestination").empty()) {
            qWarning() << "Setting NavDestination from /next" << resp;
            params.put("NavDestination", resp.toStdString());
          } else {
            qWarning() << "Got location from /next, but NavDestination already set";
          }
          // Send DELETE to clear destination server side
          deleter->sendRequest(url, HttpRequest::Method::DELETE);
        }

        // athena can set destination at any time
        param_watcher->addParam("NavDestination");
      });
    }
  }
#endif
}

#ifdef __ANDROID__
void NavigationRequest::reloadLocalLocations() {
  std::string raw = params.get("NavSavedLocations");
  if (raw.empty()) {
    raw = params.get("ApiCache_NavDestinations");
  }
  if (!raw.empty()) {
    prev_response.clear();
    parseLocationsResponse(QString::fromStdString(raw), true);
  }
}

void NavigationRequest::saveLocalLocation(const QJsonObject &place, const QString &favorite_label) {
  QJsonObject entry = place;
  if (!favorite_label.isEmpty()) {
    entry["save_type"] = NAV_TYPE_FAVORITE;
    entry["label"] = favorite_label;
  } else {
    entry["save_type"] = NAV_TYPE_RECENT;
    entry.remove("label");
  }

  QJsonArray updated;
  updated.append(entry);

  int recents = favorite_label.isEmpty() ? 1 : 0;
  for (const auto &v : locations) {
    QJsonObject existing = v.toObject();
    if (!favorite_label.isEmpty() &&
        existing["save_type"].toString() == NAV_TYPE_FAVORITE &&
        existing["label"].toString() == favorite_label) {
      continue;
    }
    if (favorite_label.isEmpty() &&
        existing["save_type"].toString() == NAV_TYPE_RECENT &&
        existing["place_name"].toString() == entry["place_name"].toString() &&
        existing["place_details"].toString() == entry["place_details"].toString()) {
      continue;
    }
    if (existing["save_type"].toString() == NAV_TYPE_RECENT) {
      if (recents >= 10) continue;
      recents++;
    }
    updated.append(existing);
  }

  QByteArray json = QJsonDocument(updated).toJson(QJsonDocument::Compact);
  params.put("NavSavedLocations", json.toStdString());
  prev_response.clear();
  parseLocationsResponse(QString::fromUtf8(json), true);
}
#endif

static void swap(QJsonValueRef v1, QJsonValueRef v2) { std::swap(v1, v2); }

void NavigationRequest::parseLocationsResponse(const QString &response, bool success) {
  if (!success || response == prev_response) return;

  prev_response = response;
  QJsonDocument doc = QJsonDocument::fromJson(response.trimmed().toUtf8());
  if (doc.isNull()) {
    qWarning() << "JSON Parse failed on navigation locations" << response;
    return;
  }

  // Sort: alphabetical FAVORITES, and then most recent (as returned by API).
  // We don't need to care about the ordering of HOME and WORK. DestinationWidget always displays them at the top.
  locations = doc.array();
  std::stable_sort(locations.begin(), locations.end(), [](const QJsonValue &a, const QJsonValue &b) {
    bool has_favorite = a["save_type"] == NAV_TYPE_FAVORITE || b["save_type"] == NAV_TYPE_FAVORITE;
    return has_favorite && (std::tuple(a["save_type"].toString(), a["place_name"].toString()) <
                            std::tuple(b["save_type"].toString(), b["place_name"].toString()));
  });
  emit locationsUpdated(locations);
}
