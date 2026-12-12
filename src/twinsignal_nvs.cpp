// TwinSignal NVS persistence (runtime config, auth vault, OTA anti-rollback)
// SPDX-License-Identifier: Apache-2.0

#if defined(ARDUINO_ARCH_ESP32)

#include "twinsignal_ble_internal.h"
#include <Preferences.h>
#include <stdio.h>
#include <string.h>

namespace TwinSignalBle {
namespace detail {

namespace {

constexpr const char* NVS_NAMESPACE = "twinsignal";
constexpr const char* AUTH_NVS_NAMESPACE = "tsauth";
constexpr uint32_t NVS_MAGIC = 0x54534331u;      // "TSC1"
constexpr uint32_t AUTH_NVS_MAGIC = 0x54534134u; // "TSA4" (Owner Claim + Recovery)

uint32_t packRgbU32(const TwinSignalRgb& c) {
  return (static_cast<uint32_t>(c.r) << 16) |
         (static_cast<uint32_t>(c.g) << 8) |
         static_cast<uint32_t>(c.b);
}

TwinSignalRgb unpackRgbU32(uint32_t packed) {
  return TwinSignalRgb{
      static_cast<uint8_t>((packed >> 16) & 0xFFu),
      static_cast<uint8_t>((packed >> 8) & 0xFFu),
      static_cast<uint8_t>(packed & 0xFFu)
  };
}

void readNvsRgbIfPresent(Preferences& prefs, const char* key, TwinSignalRgb& out) {
  if (prefs.isKey(key)) {
    out = unpackRgbU32(prefs.getUInt(key, packRgbU32(out)));
  }
}

void slotKeyName(char out[8], const char* prefix, size_t idx) {
  snprintf(out, 8, "%s%u", prefix, static_cast<unsigned>(idx));
}

bool saveAuthSlotWithPrefs(
    Preferences& authPrefs,
    size_t idx,
    const TwinSignalSecurity::AuthorizedDeviceRecord& rec
) {
  if (idx >= TWINSIGNAL_MAX_AUTHORIZED_DEVICES) return false;
  char kOcc[8], kRol[8], kCid[8], kKey[8], kLbl[8];
  slotKeyName(kOcc, "occ", idx);
  slotKeyName(kRol, "rol", idx);
  slotKeyName(kCid, "cid", idx);
  slotKeyName(kKey, "key", idx);
  slotKeyName(kLbl, "lbl", idx);
  uint8_t lblBuf[1 + TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
  lblBuf[0] = rec.labelLen;
  memcpy(lblBuf + 1, rec.label, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
  return authPrefs.putBool(kOcc, true) == sizeof(bool) &&
         authPrefs.putUChar(kRol, rec.role) == sizeof(uint8_t) &&
         authPrefs.putBytes(kCid, rec.clientId, TWINSIGNAL_AUTH_CLIENT_ID_BYTES) == TWINSIGNAL_AUTH_CLIENT_ID_BYTES &&
         authPrefs.putBytes(kKey, rec.deviceKey, TWINSIGNAL_AUTH_KEY_BYTES) == TWINSIGNAL_AUTH_KEY_BYTES &&
         authPrefs.putBytes(kLbl, lblBuf, sizeof(lblBuf)) == sizeof(lblBuf);
}

} // namespace

std::atomic<bool> s_nvsLoaded{false};
std::atomic<uint8_t> s_nvsSaveCount{0};
std::atomic<uint8_t> s_nvsErrorCount{0};

void incrementNvsErrorCount() {
  uint8_t cur = s_nvsErrorCount.load(std::memory_order_relaxed);
  while (!s_nvsErrorCount.compare_exchange_weak(
      cur, static_cast<uint8_t>(cur + 1u), std::memory_order_relaxed)) {
  }
}

bool loadConfigFromNvs(TwinSignalRuntimeConfig& cfg) {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, true)) return false;
  const uint32_t magic = prefs.getUInt("magic", 0);
  if (magic != NVS_MAGIC) {
    prefs.end();
    return false;
  }

  TwinSignalRuntimeConfig candidate = cfg;
  candidate.brightness = prefs.getUChar("bright", cfg.brightness);
  candidate.leftPixelCount = prefs.getUShort("lpx", cfg.leftPixelCount);
  candidate.rightPixelCount = prefs.getUShort("rpx", cfg.rightPixelCount);
  candidate.leftReverseSweep = prefs.getBool("lrev", cfg.leftReverseSweep);
  candidate.rightReverseSweep = prefs.getBool("rrev", cfg.rightReverseSweep);
  candidate.indicatorPeriodMs = prefs.getUShort("iper", cfg.indicatorPeriodMs);
  candidate.indicatorOnMs = prefs.getUShort("ion", cfg.indicatorOnMs);
  candidate.sweepDurationMs = prefs.getUShort("swp", cfg.sweepDurationMs);
  candidate.indicatorFadeMs = prefs.getUShort("fade", cfg.indicatorFadeMs);
  candidate.brakeStrobeMs = prefs.getUShort("bstr", cfg.brakeStrobeMs);
  candidate.brakeStrobeStepMs = prefs.getUShort("bstp", cfg.brakeStrobeStepMs);
  candidate.runStartupAnimation = prefs.getBool("srun", cfg.runStartupAnimation);
  candidate.skipStartupOnBrake = prefs.getBool("sskp", cfg.skipStartupOnBrake);
  candidate.configRevision = prefs.getUInt("rev", 1);
  if (prefs.isKey("spd")) candidate.animationSpeedPct = prefs.getUChar("spd", cfg.animationSpeedPct);
  if (prefs.isKey("ieff")) candidate.indicatorEffect = prefs.getUChar("ieff", cfg.indicatorEffect);
  if (prefs.isKey("beff")) candidate.brakeEffect = prefs.getUChar("beff", cfg.brakeEffect);
  if (prefs.isKey("seff")) candidate.startupEffect = prefs.getUChar("seff", cfg.startupEffect);
  if (prefs.isKey("peff")) candidate.passEffect = prefs.getUChar("peff", cfg.passEffect);
  readNvsRgbIfPresent(prefs, "ctail", candidate.tailColor);
  readNvsRgbIfPresent(prefs, "cbrk", candidate.brakeColor);
  readNvsRgbIfPresent(prefs, "clind", candidate.leftIndicatorColor);
  readNvsRgbIfPresent(prefs, "crind", candidate.rightIndicatorColor);
  readNvsRgbIfPresent(prefs, "cpass", candidate.passColor);
  readNvsRgbIfPresent(prefs, "cstrt", candidate.startupColor);
  prefs.end();

  if (!migrateLegacyTwinSignalConfig(candidate)) return false;
  cfg = candidate;
  return true;
}

bool saveConfigToNvs(const TwinSignalRuntimeConfig& cfg) {
  if (!validateTwinSignalConfig(cfg)) return false;
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }

  bool ok = true;
  ok &= (prefs.putUInt("magic", NVS_MAGIC) > 0);
  ok &= (prefs.putUChar("cfgver", 2u) > 0);
  ok &= (prefs.putUChar("bright", cfg.brightness) > 0);
  ok &= (prefs.putUShort("lpx", cfg.leftPixelCount) > 0);
  ok &= (prefs.putUShort("rpx", cfg.rightPixelCount) > 0);
  ok &= (prefs.putBool("lrev", cfg.leftReverseSweep) > 0);
  ok &= (prefs.putBool("rrev", cfg.rightReverseSweep) > 0);
  ok &= (prefs.putUShort("iper", cfg.indicatorPeriodMs) > 0);
  ok &= (prefs.putUShort("ion", cfg.indicatorOnMs) > 0);
  ok &= (prefs.putUShort("swp", cfg.sweepDurationMs) > 0);
  ok &= (prefs.putUShort("fade", cfg.indicatorFadeMs) > 0);
  ok &= (prefs.putUShort("bstr", cfg.brakeStrobeMs) > 0);
  ok &= (prefs.putUShort("bstp", cfg.brakeStrobeStepMs) > 0);
  ok &= (prefs.putBool("srun", cfg.runStartupAnimation) > 0);
  ok &= (prefs.putBool("sskp", cfg.skipStartupOnBrake) > 0);
  ok &= (prefs.putUInt("rev", cfg.configRevision) > 0);
  ok &= (prefs.putUChar("spd", cfg.animationSpeedPct) > 0);
  ok &= (prefs.putUChar("ieff", cfg.indicatorEffect) > 0);
  ok &= (prefs.putUChar("beff", cfg.brakeEffect) > 0);
  ok &= (prefs.putUChar("seff", cfg.startupEffect) > 0);
  ok &= (prefs.putUChar("peff", cfg.passEffect) > 0);
  ok &= (prefs.putUInt("ctail", packRgbU32(cfg.tailColor)) > 0);
  ok &= (prefs.putUInt("cbrk", packRgbU32(cfg.brakeColor)) > 0);
  ok &= (prefs.putUInt("clind", packRgbU32(cfg.leftIndicatorColor)) > 0);
  ok &= (prefs.putUInt("crind", packRgbU32(cfg.rightIndicatorColor)) > 0);
  ok &= (prefs.putUInt("cpass", packRgbU32(cfg.passColor)) > 0);
  ok &= (prefs.putUInt("cstrt", packRgbU32(cfg.startupColor)) > 0);
  prefs.end();

  if (!ok) {
    incrementNvsErrorCount();
    return false;
  }

  TwinSignalRuntimeConfig verified{};
  if (!loadConfigFromNvs(verified) || verified != cfg) {
    incrementNvsErrorCount();
    return false;
  }

  uint8_t saves = s_nvsSaveCount.load(std::memory_order_relaxed);
  while (!s_nvsSaveCount.compare_exchange_weak(
      saves, static_cast<uint8_t>(saves + 1u), std::memory_order_relaxed)) {
  }
  return true;
}

uint32_t loadMinOtaSecureVersionFromNvs() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, true)) return 0u;
  const uint32_t secVer = prefs.getUInt("minsecver", 0u);
  prefs.end();
  return secVer;
}

bool saveMinOtaSecureVersionToNvs(uint32_t secVer) {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  const bool ok = (prefs.putUInt("minsecver", secVer) == sizeof(uint32_t)) &&
                  (prefs.getUInt("minsecver", 0u) == secVer);
  prefs.end();
  if (!ok) {
    incrementNvsErrorCount();
    return false;
  }
  return true;
}

bool loadAuthFromNvsStore(
    bool& outClaimed,
    uint8_t& outAuthMode,
    uint8_t outPinSalt[TWINSIGNAL_AUTH_SALT_BYTES],
    uint8_t outPinVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    bool& outRecoveryConfigured,
    uint8_t outRecoverySalt[TWINSIGNAL_AUTH_SALT_BYTES],
    uint8_t outRecoveryVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    uint32_t& outFails,
    TwinSignalSecurity::AuthorizedDeviceTable& outTable
) {
  outClaimed = false;
  outAuthMode = TS_AUTH_MODE_NORMAL;
  outRecoveryConfigured = false;
  outFails = 0u;
  memset(outPinSalt, 0, TWINSIGNAL_AUTH_SALT_BYTES);
  memset(outPinVerifier, 0, TWINSIGNAL_AUTH_KEY_BYTES);
  memset(outRecoverySalt, 0, TWINSIGNAL_AUTH_SALT_BYTES);
  memset(outRecoveryVerifier, 0, TWINSIGNAL_AUTH_KEY_BYTES);
  outTable.clear();

  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, true)) return false;
  const uint32_t magic = authPrefs.getUInt("magic", 0);
  if (magic != AUTH_NVS_MAGIC) {
    authPrefs.end();
    return false;
  }

  const bool claimed = authPrefs.getBool("claimed", false);
  const bool hasAuthMode = authPrefs.isKey("authmode");
  const uint8_t storedAuthMode = authPrefs.getUChar("authmode", TS_AUTH_MODE_PROTECTED);
  const uint32_t fails = authPrefs.getUInt("fails", 0);
  uint8_t pSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t pVer[TWINSIGNAL_AUTH_KEY_BYTES]{};
  uint8_t rSalt[TWINSIGNAL_AUTH_SALT_BYTES]{};
  uint8_t rVer[TWINSIGNAL_AUTH_KEY_BYTES]{};

  const bool pSaltOk = authPrefs.getBytesLength("salt") == sizeof(pSalt) &&
                       authPrefs.getBytes("salt", pSalt, sizeof(pSalt)) == sizeof(pSalt);
  const bool pVerOk = authPrefs.getBytesLength("ver") == sizeof(pVer) &&
                      authPrefs.getBytes("ver", pVer, sizeof(pVer)) == sizeof(pVer);
  const bool rSaltOk = authPrefs.getBytesLength("rsalt") == sizeof(rSalt) &&
                       authPrefs.getBytes("rsalt", rSalt, sizeof(rSalt)) == sizeof(rSalt);
  const bool rVerOk = authPrefs.getBytesLength("rver") == sizeof(rVer) &&
                      authPrefs.getBytes("rver", rVer, sizeof(rVer)) == sizeof(rVer);

  for (size_t i = 0; i < TWINSIGNAL_MAX_AUTHORIZED_DEVICES; ++i) {
    char kOcc[8], kRol[8], kCid[8], kKey[8], kLbl[8];
    slotKeyName(kOcc, "occ", i);
    slotKeyName(kRol, "rol", i);
    slotKeyName(kCid, "cid", i);
    slotKeyName(kKey, "key", i);
    slotKeyName(kLbl, "lbl", i);
    if (!authPrefs.getBool(kOcc, false)) continue;

    TwinSignalSecurity::AuthorizedDeviceRecord rec{};
    rec.occupied = true;
    rec.role = authPrefs.getUChar(kRol, TS_ROLE_DEVICE);
    uint8_t lblBuf[1 + TWINSIGNAL_AUTH_LABEL_MAX_BYTES]{};
    const bool okCid = authPrefs.getBytesLength(kCid) == sizeof(rec.clientId) &&
                       authPrefs.getBytes(kCid, rec.clientId, sizeof(rec.clientId)) == sizeof(rec.clientId);
    const bool okKey = authPrefs.getBytesLength(kKey) == sizeof(rec.deviceKey) &&
                       authPrefs.getBytes(kKey, rec.deviceKey, sizeof(rec.deviceKey)) == sizeof(rec.deviceKey);
    const size_t lblBytes = authPrefs.getBytesLength(kLbl);
    if (okCid && okKey && lblBytes == sizeof(lblBuf) &&
        authPrefs.getBytes(kLbl, lblBuf, sizeof(lblBuf)) == sizeof(lblBuf)) {
      rec.labelLen = lblBuf[0];
      memcpy(rec.label, lblBuf + 1, TWINSIGNAL_AUTH_LABEL_MAX_BYTES);
    }
    if (okCid && okKey) {
      outTable.setSlotDirect(i, rec);
    }
    rec.reset();
  }
  authPrefs.end();

  bool loaded = false;
  if (claimed && pSaltOk && pVerOk &&
      TwinSignalSecurity::isNonZero(pVer, sizeof(pVer)) &&
      outTable.hasOwner()) {
    outClaimed = true;
    outAuthMode = migrateLegacyAuthMode(true, hasAuthMode, storedAuthMode);
    memcpy(outPinSalt, pSalt, TWINSIGNAL_AUTH_SALT_BYTES);
    memcpy(outPinVerifier, pVer, TWINSIGNAL_AUTH_KEY_BYTES);
    if (rSaltOk && rVerOk && TwinSignalSecurity::isNonZero(rVer, sizeof(rVer))) {
      outRecoveryConfigured = true;
      memcpy(outRecoverySalt, rSalt, TWINSIGNAL_AUTH_SALT_BYTES);
      memcpy(outRecoveryVerifier, rVer, TWINSIGNAL_AUTH_KEY_BYTES);
    }
    outFails = fails;
    loaded = true;
  } else {
    outAuthMode = TS_AUTH_MODE_NORMAL;
    outTable.clear();
  }

  memset(pSalt, 0, sizeof(pSalt));
  memset(pVer, 0, sizeof(pVer));
  memset(rSalt, 0, sizeof(rSalt));
  memset(rVer, 0, sizeof(rVer));
  return loaded;
}

bool savePinThrottleToNvs(uint32_t fails) {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  const bool ok = authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
                  authPrefs.putUInt("fails", fails) == sizeof(uint32_t);
  authPrefs.end();
  if (!ok) incrementNvsErrorCount();
  return ok;
}

bool savePinVerifierToNvs(
    const uint8_t salt[TWINSIGNAL_AUTH_SALT_BYTES],
    const uint8_t verifier[TWINSIGNAL_AUTH_KEY_BYTES]
) {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  const bool ok =
      authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
      authPrefs.putBool("claimed", true) == sizeof(bool) &&
      authPrefs.putBytes("salt", salt, TWINSIGNAL_AUTH_SALT_BYTES) == TWINSIGNAL_AUTH_SALT_BYTES &&
      authPrefs.putBytes("ver", verifier, TWINSIGNAL_AUTH_KEY_BYTES) == TWINSIGNAL_AUTH_KEY_BYTES &&
      authPrefs.putUInt("fails", 0u) == sizeof(uint32_t);
  authPrefs.end();
  if (!ok) incrementNvsErrorCount();
  return ok;
}

bool saveAuthModeToNvs(uint8_t mode) {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  const bool ok = authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
                  authPrefs.putUChar("authmode", mode) == sizeof(uint8_t);
  authPrefs.end();
  if (!ok) incrementNvsErrorCount();
  return ok;
}

bool saveOwnerEnrollmentToNvs(
    const uint8_t pinSalt[TWINSIGNAL_AUTH_SALT_BYTES],
    const uint8_t pinVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    const uint8_t recSalt[TWINSIGNAL_AUTH_SALT_BYTES],
    const uint8_t recVerifier[TWINSIGNAL_AUTH_KEY_BYTES],
    const TwinSignalSecurity::AuthorizedDeviceRecord& ownerRec
) {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  if (!authPrefs.clear()) {
    authPrefs.end();
    incrementNvsErrorCount();
    return false;
  }
  const bool ok =
      authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
      authPrefs.putBool("claimed", true) == sizeof(bool) &&
      authPrefs.putUChar("authmode", TS_AUTH_MODE_PROTECTED) == sizeof(uint8_t) &&
      authPrefs.putBytes("salt", pinSalt, TWINSIGNAL_AUTH_SALT_BYTES) == TWINSIGNAL_AUTH_SALT_BYTES &&
      authPrefs.putBytes("ver", pinVerifier, TWINSIGNAL_AUTH_KEY_BYTES) == TWINSIGNAL_AUTH_KEY_BYTES &&
      authPrefs.putBytes("rsalt", recSalt, TWINSIGNAL_AUTH_SALT_BYTES) == TWINSIGNAL_AUTH_SALT_BYTES &&
      authPrefs.putBytes("rver", recVerifier, TWINSIGNAL_AUTH_KEY_BYTES) == TWINSIGNAL_AUTH_KEY_BYTES &&
      authPrefs.putUInt("fails", 0u) == sizeof(uint32_t) &&
      saveAuthSlotWithPrefs(authPrefs, 0u, ownerRec);
  if (!ok) {
    authPrefs.clear();
    incrementNvsErrorCount();
  }
  authPrefs.end();
  return ok;
}

bool saveAuthSlotToNvs(size_t idx, const TwinSignalSecurity::AuthorizedDeviceRecord& rec) {
  if (idx >= TWINSIGNAL_MAX_AUTHORIZED_DEVICES) return false;
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  const bool ok = authPrefs.putUInt("magic", AUTH_NVS_MAGIC) == sizeof(uint32_t) &&
                  saveAuthSlotWithPrefs(authPrefs, idx, rec);
  authPrefs.end();
  if (!ok) incrementNvsErrorCount();
  return ok;
}

bool clearAuthSlotInNvs(size_t idx) {
  if (idx >= TWINSIGNAL_MAX_AUTHORIZED_DEVICES) return false;
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  char kOcc[8], kRol[8], kCid[8], kKey[8], kLbl[8];
  slotKeyName(kOcc, "occ", idx);
  slotKeyName(kRol, "rol", idx);
  slotKeyName(kCid, "cid", idx);
  slotKeyName(kKey, "key", idx);
  slotKeyName(kLbl, "lbl", idx);
  bool ok = true;
  if (authPrefs.isKey(kOcc)) ok &= authPrefs.remove(kOcc);
  if (authPrefs.isKey(kRol)) ok &= authPrefs.remove(kRol);
  if (authPrefs.isKey(kCid)) ok &= authPrefs.remove(kCid);
  if (authPrefs.isKey(kKey)) ok &= authPrefs.remove(kKey);
  if (authPrefs.isKey(kLbl)) ok &= authPrefs.remove(kLbl);
  authPrefs.end();
  if (!ok) incrementNvsErrorCount();
  return ok;
}

bool clearAllAuthInNvs() {
  Preferences authPrefs;
  if (!authPrefs.begin(AUTH_NVS_NAMESPACE, false)) {
    incrementNvsErrorCount();
    return false;
  }
  const bool ok = authPrefs.clear();
  authPrefs.end();
  if (!ok) incrementNvsErrorCount();
  return ok;
}

} // namespace detail
} // namespace TwinSignalBle

#endif
