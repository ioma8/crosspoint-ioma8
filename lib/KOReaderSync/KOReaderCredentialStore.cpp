#include "KOReaderCredentialStore.h"

#include <Logging.h>
#include <MD5Builder.h>
#include <ObfuscationUtils.h>
#include <base64.h>

namespace {
// Default sync server URL. crosspoint-sync speaks the full KOSync protocol, so
// pointing at any other kosync server (e.g. https://sync.koreader.rocks:443)
// still works via the custom server URL setting.
constexpr char DEFAULT_SERVER_URL[] = "https://sync.crosspointreader.com";

// Default before config version 2. Configs saved without a version stamp and an
// empty serverUrl were implicitly syncing here — they get pinned on upgrade.
constexpr char LEGACY_DEFAULT_SERVER_URL[] = "https://sync.koreader.rocks:443";

// Bumped when a change to defaults would alter behavior for existing configs.
constexpr uint8_t CONFIG_VERSION = 3;
}  // namespace

void KOReaderCredentialStore::ensureLoaded() const {
  if (loaded || loading) return;
  loading = true;
  // loadFromFile takes storeMutex. Callers that already hold it (toJson via
  // saveToFile, fromJson) must set loading first so this does not re-enter.
  const_cast<KOReaderCredentialStore*>(this)->loadFromFile();
  loading = false;
  loaded = true;
}

void KOReaderCredentialStore::toJson(JsonDocument& doc) const {
  // Members, not getters: saveToFile holds storeMutex, and a getter would
  // loadFromFile and deadlock on that mutex.
  doc["cfgVersion"] = CONFIG_VERSION;
  doc["username"] = username;
  doc["password_obf"] = obfuscation::obfuscateToBase64(password);
  doc["serverUrl"] = serverUrl;
  doc["serverType"] = static_cast<uint8_t>(serverType);
  doc["matchMethod"] = static_cast<uint8_t>(matchMethod);
  doc["sendMetadata"] = sendMetadata;
  doc["syncClippings"] = syncClippings;
  doc["syncOnSleep"] = syncOnSleep;
  doc["syncBehavior"] = static_cast<uint8_t>(syncBehavior);
  JsonArray headers = doc["headers"].to<JsonArray>();
  for (const auto& header : customHeaders) {
    JsonObject headerObj = headers.add<JsonObject>();
    headerObj["name"] = header.name;
    headerObj["value_obf"] = obfuscation::obfuscateToBase64(header.value);
  }
}

bool KOReaderCredentialStore::fromJson(JsonVariantConst doc) {
  const bool outerLoading = loading;
  loading = true;

  std::string user = doc["username"] | "";

  bool needsResave = false;
  std::string pass = extractPassword(doc, needsResave);

  setCredentials(user, pass);
  setServerUrl(doc["serverUrl"] | "");

  // The default server changed in config v2 (sync.koreader.rocks -> crosspoint-sync).
  // A pre-v2 config with credentials and no explicit URL was actively syncing
  // against the old default — pin that URL so the upgrade doesn't switch servers
  // out from under the user. Fresh setups get the new default.
  const uint8_t cfgVersion = doc["cfgVersion"] | (uint8_t)1;
  if (cfgVersion < 2) {
    if (getServerUrl().empty() && hasCredentials()) {
      LOG_DBG("KRS", "Pre-v2 config used the old default server; pinning %s", LEGACY_DEFAULT_SERVER_URL);
      setServerUrl(LEGACY_DEFAULT_SERVER_URL);
    }
    needsResave = true;
  }

  // v3 replaces hostname-based enhanced-progress detection with an explicit
  // protocol profile. Preserve previous behavior on upgrade: only the built-in
  // CrossPoint URL was enhanced, while every custom URL was strict KOSync.
  const JsonVariantConst serverTypeValue = doc["serverType"];
  if (cfgVersion < CONFIG_VERSION || serverTypeValue.isNull()) {
    setServerType(getBaseUrl() == DEFAULT_SERVER_URL ? KOReaderServerType::CROSSPOINT : KOReaderServerType::KOSYNC);
    needsResave = true;
  } else {
    const uint8_t type = serverTypeValue.as<uint8_t>();
    if (type <= static_cast<uint8_t>(KOReaderServerType::OTHER)) {
      setServerType(static_cast<KOReaderServerType>(type));
    } else {
      LOG_DBG("KRS", "Invalid serverType %u in JSON, resetting to KOSYNC", type);
      setServerType(KOReaderServerType::KOSYNC);
      needsResave = true;
    }
  }

  uint8_t method = doc["matchMethod"] | (uint8_t)0;
  if (method <= static_cast<uint8_t>(DocumentMatchMethod::BINARY)) {
    setMatchMethod(static_cast<DocumentMatchMethod>(method));
  } else {
    LOG_DBG("KRS", "Invalid matchMethod %u in JSON, resetting to FILENAME", method);
    setMatchMethod(DocumentMatchMethod::FILENAME);
  }
  setSendMetadata(doc["sendMetadata"] | false);
  setSyncClippings(doc["syncClippings"] | false);
  setSyncOnSleep(doc["syncOnSleep"] | false);

  size_t headerIndex = 0;
  for (JsonObjectConst headerObj : doc["headers"].as<JsonArrayConst>()) {
    if (headerIndex >= MAX_CUSTOM_HEADERS) break;
    customHeaders[headerIndex].name = headerObj["name"] | "";
    customHeaders[headerIndex].value = obfuscation::deobfuscateFromBase64(headerObj["value_obf"] | "");
    headerIndex++;
  }

  const JsonVariantConst behaviorValue = doc["syncBehavior"];
  const bool missingBehavior = behaviorValue.isNull();
  uint8_t behavior = behaviorValue | static_cast<uint8_t>(KOReaderSyncBehavior::ASK_EVERY_TIME);
  if (behavior <= static_cast<uint8_t>(KOReaderSyncBehavior::SMART)) {
    setSyncBehavior(static_cast<KOReaderSyncBehavior>(behavior));
    needsResave = needsResave || missingBehavior;
  } else {
    LOG_DBG("KRS", "Invalid syncBehavior %u in JSON, resetting to ASK_EVERY_TIME", behavior);
    setSyncBehavior(KOReaderSyncBehavior::ASK_EVERY_TIME);
    needsResave = true;
  }

  if (needsResave) {
    LOG_DBG("KRS", "Resaving KOReader credentials to update format");
    requestResave();
  }

  loaded = true;
  loading = outerLoading;
  return true;
}

void KOReaderCredentialStore::setCredentials(const std::string& user, const std::string& pass) {
  ensureLoaded();
  username = user;
  password = pass;
  LOG_DBG("KRS", "Set credentials for user: %s", user.c_str());
}

const std::string& KOReaderCredentialStore::getUsername() const {
  ensureLoaded();
  return username;
}

const std::string& KOReaderCredentialStore::getPassword() const {
  ensureLoaded();
  return password;
}

std::string KOReaderCredentialStore::getMd5Password() const {
  ensureLoaded();
  if (password.empty()) {
    return "";
  }

  // Calculate MD5 hash of password using ESP32's MD5Builder
  MD5Builder md5;
  md5.begin();
  md5.add(password.c_str());
  md5.calculate();

  return md5.toString().c_str();
}

std::string KOReaderCredentialStore::getBasicAuthorization() const {
  ensureLoaded();
  const std::string credentials = username + ":" + password;
  return std::string("Basic ") + base64::encode(credentials.c_str()).c_str();
}

bool KOReaderCredentialStore::hasCredentials() const {
  ensureLoaded();
  return !username.empty() && !password.empty();
}

void KOReaderCredentialStore::setServerUrl(const std::string& url) {
  ensureLoaded();
  serverUrl = url;
  LOG_DBG("KRS", "Set server URL: %s", url.empty() ? "(default)" : url.c_str());
}

const std::string& KOReaderCredentialStore::getServerUrl() const {
  ensureLoaded();
  return serverUrl;
}

std::string KOReaderCredentialStore::getBaseUrl() const {
  ensureLoaded();
  std::string url;
  if (serverUrl.empty()) {
    url = DEFAULT_SERVER_URL;
  } else if (serverUrl.find("://") == std::string::npos) {
    // Normalize URL: add http:// if no protocol specified (local servers typically don't have SSL)
    url = "http://" + serverUrl;
  } else {
    url = serverUrl;
  }

  // Strip trailing slashes to avoid double-slash in API paths
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }

  return url;
}

KOReaderServerType KOReaderCredentialStore::getServerType() const {
  ensureLoaded();
  return serverType;
}

void KOReaderCredentialStore::setServerType(KOReaderServerType type) {
  ensureLoaded();
  if (static_cast<uint8_t>(type) > static_cast<uint8_t>(KOReaderServerType::OTHER)) {
    type = KOReaderServerType::KOSYNC;
  }
  serverType = type;
  LOG_DBG("KRS", "Set server type: %u", static_cast<unsigned>(type));
}

DocumentMatchMethod KOReaderCredentialStore::getMatchMethod() const {
  ensureLoaded();
  return matchMethod;
}

void KOReaderCredentialStore::setMatchMethod(DocumentMatchMethod method) {
  ensureLoaded();
  matchMethod = method;
  LOG_DBG("KRS", "Set match method: %s", method == DocumentMatchMethod::FILENAME ? "Filename" : "Binary");
}

void KOReaderCredentialStore::setSendMetadata(bool enabled) {
  ensureLoaded();
  sendMetadata = enabled;
  LOG_DBG("KRS", "Set send metadata: %s", enabled ? "true" : "false");
}

bool KOReaderCredentialStore::getSendMetadata() const {
  ensureLoaded();
  return sendMetadata;
}

void KOReaderCredentialStore::setSyncClippings(bool enabled) {
  ensureLoaded();
  syncClippings = enabled;
}

bool KOReaderCredentialStore::getSyncClippings() const {
  ensureLoaded();
  return syncClippings;
}

void KOReaderCredentialStore::setSyncOnSleep(bool enabled) {
  ensureLoaded();
  syncOnSleep = enabled;
}

bool KOReaderCredentialStore::getSyncOnSleep() const {
  ensureLoaded();
  return syncOnSleep;
}

void KOReaderCredentialStore::setSyncBehavior(KOReaderSyncBehavior behavior) {
  ensureLoaded();
  if (static_cast<uint8_t>(behavior) > static_cast<uint8_t>(KOReaderSyncBehavior::SMART)) {
    behavior = KOReaderSyncBehavior::ASK_EVERY_TIME;
  }
  syncBehavior = behavior;
  LOG_DBG("KRS", "Set sync behavior: %s", behavior == KOReaderSyncBehavior::SMART ? "Smart" : "Ask");
}

KOReaderSyncBehavior KOReaderCredentialStore::getSyncBehavior() const {
  ensureLoaded();
  return syncBehavior;
}

void KOReaderCredentialStore::setCustomHeader(size_t index, const std::string& name, const std::string& value) {
  ensureLoaded();
  if (index >= MAX_CUSTOM_HEADERS) return;
  customHeaders[index].name = name;
  customHeaders[index].value = value;
  LOG_DBG("KRS", "Set custom header %zu: %s", index, name.empty() ? "(cleared)" : name.c_str());
}

const std::array<HttpHeader, KOReaderCredentialStore::MAX_CUSTOM_HEADERS>& KOReaderCredentialStore::getCustomHeaders()
    const {
  ensureLoaded();
  return customHeaders;
}
