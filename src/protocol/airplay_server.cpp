#include "protocol/airplay_server.h"

#include <winsock2.h>
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <string>

#include <spdlog/spdlog.h>

extern "C" {
#include "raop.h"
#include "dnssd_shim.h"
}

#include "common/strings.h"
#include "discovery/txt_records.h"

namespace mar::protocol {
namespace {

AirPlayServer* Self(void* cls) { return static_cast<AirPlayServer*>(cls); }

int ParseLogLevel(const std::string& s) {
  if (s == "error") return LOGGER_ERR;
  if (s == "warning") return LOGGER_WARNING;
  if (s == "debug") return LOGGER_DEBUG;
  return LOGGER_INFO;
}

bool ParseMac(const std::string& text, unsigned char out[6]) {
  unsigned int b[6];
  if (sscanf_s(text.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6)
    return false;
  for (int i = 0; i < 6; ++i) out[i] = static_cast<unsigned char>(b[i]);
  return true;
}

// ---- C callbacks (called on UxPlay threads) --------------------------------------------------

void cb_log(void* cls, int level, const char* msg) {
  std::string m = msg ? msg : "";
  while (!m.empty() && (m.back() == '\n' || m.back() == '\r')) m.pop_back();
  if (auto* s = Self(cls)) {
    if (level > s->log_level()) return;
  }
  if (level <= LOGGER_ERR) spdlog::error("[airplay] {}", m);
  else if (level == LOGGER_WARNING) spdlog::warn("[airplay] {}", m);
  else if (level <= LOGGER_INFO) spdlog::info("[airplay] {}", m);
  else spdlog::debug("[airplay] {}", m);
}

// Audio arrival timing, logged every 10 s in the same terms as the video "Video timing" line
// (arrival - timestamp; negative = the packet arrived before its presentation time). Only the
// RAOP audio thread touches it.
struct AudioTiming {
  std::uint64_t packets = 0;
  std::int64_t min = 0, max = 0, sum = 0;      // vs shared media clock
  std::int64_t ntp_min = 0, ntp_max = 0, ntp_sum = 0;
  std::uint64_t ntp_count = 0;
  std::int64_t next_log = 0;
} g_audio_timing;

void NoteAudioTiming(std::int64_t now, std::int64_t pts, std::uint64_t ntp_local) {
  AudioTiming& t = g_audio_timing;
  const std::int64_t lag = now - pts;
  if (t.packets == 0 || lag < t.min) t.min = lag;
  if (t.packets == 0 || lag > t.max) t.max = lag;
  t.sum += lag;
  ++t.packets;
  if (ntp_local) {
    const std::int64_t nl = now - static_cast<std::int64_t>(ntp_local);
    if (t.ntp_count == 0 || nl < t.ntp_min) t.ntp_min = nl;
    if (t.ntp_count == 0 || nl > t.ntp_max) t.ntp_max = nl;
    t.ntp_sum += nl;
    ++t.ntp_count;
  }
  if (t.next_log == 0) t.next_log = now + 10'000'000'000LL;
  if (now < t.next_log) return;
  spdlog::info("Audio timing (10 s): {} packets | arrival lag vs media clock min/avg/max {:.1f}/{:.1f}/{:.1f} ms | "
               "vs UxPlay NTP {:.1f}/{:.1f}/{:.1f} ms",
               t.packets, t.min / 1e6, t.sum / 1e6 / static_cast<double>(t.packets), t.max / 1e6,
               t.ntp_count ? t.ntp_min / 1e6 : 0.0,
               t.ntp_count ? t.ntp_sum / 1e6 / static_cast<double>(t.ntp_count) : 0.0,
               t.ntp_count ? t.ntp_max / 1e6 : 0.0);
  t = AudioTiming{};
  t.next_log = now + 10'000'000'000LL;
}

void cb_audio_process(void* cls, raop_ntp_t*, audio_decode_struct* d) {
  auto* s = Self(cls);
  if (!s->audio() || !d || !d->data || d->data_len <= 0) return;
  const std::uint64_t steps_before = s->clock()->steps();
  const std::int64_t pts = s->clock()->ToLocal(d->ntp_time_remote, d->ntp_time_local);
  if (s->clock()->steps() != steps_before)
    spdlog::info("Media clock re-synced to UxPlay NTP by {:+.1f} ms (audio packet)", s->clock()->last_step_ns() / 1e6);
  NoteAudioTiming(sync::MediaClock::NowNs(), pts, d->ntp_time_local);
  s->audio()->OnAudioPacket(d->data, static_cast<std::size_t>(d->data_len), pts, d->ct);
}

void cb_video_process(void* cls, raop_ntp_t*, video_decode_struct* d) {
  auto* s = Self(cls);
  if (!s->video() || !d || !d->data || d->data_len <= 0) return;
  const std::uint64_t steps_before = s->clock()->steps();
  const std::int64_t pts = s->clock()->ToLocal(d->ntp_time_remote, d->ntp_time_local);
  if (s->clock()->steps() != steps_before)
    spdlog::info("Media clock re-synced to UxPlay NTP by {:+.1f} ms (video packet)", s->clock()->last_step_ns() / 1e6);
  s->video()->OnVideoFrame(d->data, static_cast<std::size_t>(d->data_len), pts,
                           static_cast<std::int64_t>(d->ntp_time_local), d->is_h265);
}

void cb_video_pause(void*) {}
void cb_video_resume(void*) {}
void cb_conn_feedback(void*) {}

void cb_conn_reset(void* cls, int reason) {
  auto* s = Self(cls);
  spdlog::warn("AirPlay connection reset (reason {}){}", reason,
               reason == 1 ? ": lost connection with client (network problem?)" : "");
  if (s->video()) s->video()->OnVideoStop();
  if (s->audio()) s->audio()->OnAudioStop();
  s->clock()->Reset();
  if (s->callbacks().on_connection_reset) s->callbacks().on_connection_reset();
}

void cb_video_reset(void* cls, reset_type_t type) {
  auto* s = Self(cls);
  spdlog::info("Video reset (type {})", static_cast<int>(type));
  if (type == RESET_TYPE_ON_VIDEO_PLAY) return;
  if (s->video()) s->video()->OnVideoStop();
  s->clock()->Reset();
}

void cb_conn_init(void* cls) {
  const int n = ++Self(cls)->open_connections;
  spdlog::info("Open connections: {}", n);
}

void cb_conn_destroy(void* cls) {
  auto* s = Self(cls);
  const int n = --s->open_connections;
  spdlog::info("Open connections: {}", n);
  if (n <= 0) {
    s->open_connections = 0;
    s->ForgetClient();
    if (s->audio()) s->audio()->OnAudioStop();
    if (s->video()) s->video()->OnVideoStop();
    s->clock()->Reset();
  }
}

void cb_audio_flush(void* cls) {
  if (Self(cls)->audio()) Self(cls)->audio()->OnAudioFlush();
}
void cb_video_flush(void* cls) {
  if (Self(cls)->video()) Self(cls)->video()->OnVideoFlush();
}
double cb_audio_set_client_volume(void*) { return 0.0; }
void cb_audio_set_volume(void* cls, float volume) {
  if (Self(cls)->audio()) Self(cls)->audio()->OnAudioVolume(volume);
}
void cb_audio_set_metadata(void*, const void*, int) {}
void cb_audio_set_coverart(void*, const void*, int) {}
void cb_audio_stop_coverart_rendering(void*) {}
void cb_audio_remote_control_id(void*, const char*, const char*) {}
void cb_audio_set_progress(void*, uint32_t*, uint32_t*, uint32_t*) {}

void cb_audio_get_format(void* cls, unsigned char* ct, unsigned short* spf, bool* using_screen,
                                    bool* is_media, uint64_t* audio_format) {
  spdlog::info("Audio format: ct={} spf={} usingScreen={} isMedia={} audioFormat=0x{:x}", *ct, *spf,
               *using_screen, *is_media, *audio_format);
  if (Self(cls)->audio()) Self(cls)->audio()->OnAudioFormat(*ct, *spf);
}

void cb_video_report_size(void*, float* ws, float* hs, float* w, float* h) {
  spdlog::info("Video size: source {}x{}, display {}x{}", *ws, *hs, *w, *h);
}
void cb_mirror_video_running(void*, bool running) {
  spdlog::info("Mirroring {}", running ? "started" : "stopped");
}

void cb_report_client_request(void* cls, char* deviceid, char* model, char* name, const char* remote_ip,
                              bool* admit) {
  const std::string who = std::string(name ? name : "?") + " (" + (model ? model : "?") + ", " +
                          (deviceid ? deviceid : "?") + ", " + (remote_ip ? remote_ip : "?") + ")";
  *admit = Self(cls)->AdmitClient(deviceid ? deviceid : "", model ? model : "", remote_ip ? remote_ip : "");
  spdlog::info("Connection request from {}{}", who, *admit ? "" : ": refused (new connections are blocked)");
  if (!*admit) return;
  if (Self(cls)->callbacks().on_client) Self(cls)->callbacks().on_client(who);
}

void cb_display_pin(void*, char* pin) { spdlog::info("PIN: {}", pin ? pin : ""); }
void cb_register_client(void*, const char*, const char*, const char*) {}
bool cb_check_register(void*, const char*) { return false; }
const char* cb_passwd(void*, int* len) {
  *len = 0;  // no password
  return nullptr;
}
void cb_export_dacp(void*, const char*, const char*) {}

int cb_video_set_codec(void* cls, video_codec_t codec) {
  const bool h265 = codec == VIDEO_CODEC_H265;
  spdlog::info("Video codec: {}", h265 ? "HEVC" : "H.264");
  if (Self(cls)->video()) Self(cls)->video()->OnVideoCodec(h265);
  return 0;
}

// HLS (AirPlay video URLs) is not advertised; these are never expected to run.
void cb_on_video_play(void*, const char*, const float) {}
void cb_on_video_scrub(void*, const float) {}
void cb_on_video_rate(void*, const float) {}
void cb_on_video_stop(void*) {}
void cb_on_video_acquire_playback_info(void*, playback_info_t*) {}
float cb_on_video_playlist_remove(void*) { return 0.0f; }

}  // namespace

AirPlayServer::~AirPlayServer() { Stop(); }

// While blocking, only the sender that is already connected may (re)negotiate; its own repeated
// SETUP requests (audio stream, reconnects of the same device) keep working.
bool AirPlayServer::AdmitClient(const std::string& device_id, const std::string& model, const std::string& remote_ip) {
  std::lock_guard lock(client_mu_);
  const bool ok = !block_new_ || (!active_client_id_.empty() && device_id == active_client_id_);
  if (ok && !device_id.empty()) active_client_id_ = device_id;
  if (ok) client_model_ = model;
  if (ok) client_ip_ = IsAddressText(remote_ip) ? remote_ip : std::string();
  return ok;
}

void AirPlayServer::ForgetClient() {
  std::lock_guard lock(client_mu_);
  active_client_id_.clear();
  client_ip_.clear();
  client_model_.clear();
}


std::string AirPlayServer::client_ip() const {
  std::lock_guard lock(client_mu_);
  return client_ip_;
}

std::string AirPlayServer::client_model() const {
  std::lock_guard lock(client_mu_);
  return client_model_;
}

bool AirPlayServer::IsMacModel(const std::string& model) {
  return model.rfind("Mac", 0) == 0 || model.rfind("iMac", 0) == 0;
}

// utils_ipaddress_to_string writes "a.b.c.d", "fe80::xxxx:xxxx:xxxx:xxxx%<zone>" or eight full IPv6
// groups.
bool AirPlayServer::IsAddressText(const std::string& v) {
  if (v.empty() || v.size() > 64) return false;
  for (char c : v) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '.' ||
                    c == ':' || c == '%';
    if (!ok) return false;
  }
  return true;
}

bool AirPlayServer::Start(Config& cfg, IVideoSink* video, IAudioSink* audio, sync::MediaClock* clock,
                          Callbacks cbs) {
  Stop();
  video_ = video;
  audio_ = audio;
  clock_ = clock;
  cbs_ = std::move(cbs);
  open_connections = 0;
  ForgetClient();

  unsigned char hw[6];
  if (!ParseMac(cfg.device_id, hw)) {
    spdlog::error("Invalid device_id '{}'", cfg.device_id);
    return false;
  }
  int err = 0;
  dnssd_ = dnssd_init(cfg.device_name.c_str(), static_cast<int>(cfg.device_name.size()),
                      reinterpret_cast<const char*>(hw), 6, &err, 0);
  if (!dnssd_) {
    spdlog::error("dnssd_init failed ({})", err);
    return false;
  }
  // Same feature choices as UxPlay's defaults; HLS (bits 0, 4) off; HEVC per config.
  dnssd_set_airplay_features(dnssd_, 0, 0);
  dnssd_set_airplay_features(dnssd_, 4, 0);
  dnssd_set_airplay_features(dnssd_, 27, 1);
  dnssd_set_airplay_features(dnssd_, 42, cfg.h265 ? 1 : 0);

  raop_callbacks_t c{};
  c.cls = this;
  c.audio_process = cb_audio_process;
  c.video_process = cb_video_process;
  c.video_pause = cb_video_pause;
  c.video_resume = cb_video_resume;
  c.conn_feedback = cb_conn_feedback;
  c.conn_reset = cb_conn_reset;
  c.video_reset = cb_video_reset;
  c.conn_init = cb_conn_init;
  c.conn_destroy = cb_conn_destroy;
  c.audio_flush = cb_audio_flush;
  c.video_flush = cb_video_flush;
  c.audio_set_client_volume = cb_audio_set_client_volume;
  c.audio_set_volume = cb_audio_set_volume;
  c.audio_set_metadata = cb_audio_set_metadata;
  c.audio_set_coverart = cb_audio_set_coverart;
  c.audio_stop_coverart_rendering = cb_audio_stop_coverart_rendering;
  c.audio_remote_control_id = cb_audio_remote_control_id;
  c.audio_set_progress = cb_audio_set_progress;
  c.audio_get_format = cb_audio_get_format;
  c.video_report_size = cb_video_report_size;
  c.mirror_video_running = cb_mirror_video_running;
  c.report_client_request = cb_report_client_request;
  c.display_pin = cb_display_pin;
  c.register_client = cb_register_client;
  c.check_register = cb_check_register;
  c.passwd = cb_passwd;
  c.export_dacp = cb_export_dacp;
  c.video_set_codec = cb_video_set_codec;
  c.on_video_play = cb_on_video_play;
  c.on_video_scrub = cb_on_video_scrub;
  c.on_video_rate = cb_on_video_rate;
  c.on_video_stop = cb_on_video_stop;
  c.on_video_acquire_playback_info = cb_on_video_acquire_playback_info;
  c.on_video_playlist_remove = cb_on_video_playlist_remove;

  raop_ = raop_init(&c);
  if (!raop_) {
    spdlog::error("raop_init failed");
    Stop();
    return false;
  }
  raop_set_log_callback(raop_, cb_log, this);
  log_level_ = ParseLogLevel(cfg.protocol_log_level);
  raop_set_log_level(raop_, log_level_.load());

  // The pairing identity (Ed25519 key) is kept in %APPDATA% so the advertised pk stays stable.
  const std::wstring dir = AppDataDir();
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::string keyfile = WideToUtf8(dir + L"\\pairing_key.pem");
  if (raop_init2(raop_, 1 /*nohold*/, cfg.device_id.c_str(), keyfile.c_str())) {
    spdlog::error("raop_init2 failed (key file {})", keyfile);
    raop_destroy(raop_);
    raop_ = nullptr;
    Stop();
    return false;
  }

  raop_set_plist(raop_, "width", cfg.display_width);
  raop_set_plist(raop_, "height", cfg.display_height);
  raop_set_plist(raop_, "refreshRate", cfg.refresh_rate);
  raop_set_plist(raop_, "maxFPS", cfg.max_fps);

  unsigned short tcp[2] = {0, cfg.airplay_port};  // mirror data port dynamic, control port fixed
  unsigned short udp[3] = {0, 0, 0};              // timing/control/data dynamic
  raop_set_tcp_ports(raop_, tcp);
  raop_set_udp_ports(raop_, udp);
  unsigned short port = raop_get_port(raop_);
  if (raop_start_httpd(raop_, &port) < 0) {
    spdlog::error("Could not start the AirPlay server on TCP {}. Is another AirPlay receiver running?",
                  cfg.airplay_port);
    Stop();
    return false;
  }
  raop_set_port(raop_, port);
  port_ = port;
  raop_set_dnssd(raop_, dnssd_);  // also hands the pairing public key (pk) to the shim

  const char* pk = mar_dnssd_get_pk(dnssd_);
  if (pk) cfg.pk = pk;
  const std::uint64_t f = dnssd_get_airplay_features(dnssd_);
  char features[32];
  std::snprintf(features, sizeof(features), "0x%X,0x%X", static_cast<unsigned>(f & 0xFFFFFFFFu),
                static_cast<unsigned>(f >> 32));
  cfg.features = features;
  cfg.airplay_port = port;

  const std::string a = discovery::EncodeTxt(discovery::BuildAirplayTxt(cfg));
  const std::string r = discovery::EncodeTxt(discovery::BuildRaopTxt(cfg));
  mar_dnssd_set_txt(dnssd_, a.data(), static_cast<int>(a.size()), r.data(), static_cast<int>(r.size()));

  spdlog::info("AirPlay server running on TCP {} (IPv4 + IPv6), features {}, display {}x{}@{} "
               "maxFPS {}, HEVC {}", port, cfg.features, cfg.display_width, cfg.display_height,
               cfg.refresh_rate, cfg.max_fps, cfg.h265 ? "on" : "off");
  return true;
}

void AirPlayServer::Stop() {
  if (raop_) {
    raop_destroy(raop_);  // stops httpd and all sessions
    raop_ = nullptr;
  }
  if (dnssd_) {
    dnssd_destroy(dnssd_);
    dnssd_ = nullptr;
  }
  port_ = 0;
}

}  // namespace mar::protocol
