#include "transport/device_ops_plugin.h"

#include "config/stream_config.h"
#include "core/device_pipeline.h"
#include "device/device_control.h"
#include "media/detection.h"

#include <zn/util/log.h>

#include <cstdlib>
#include <cstring>
#include <vector>

namespace zsmart::transport {
namespace {

constexpr int kChannelId = 0;
constexpr auto kEventMinInterval = std::chrono::milliseconds(1000);

int stream_id_of(const char* stream)
{
    if (!stream || !stream[0]) {
        return -1;
    }
    return ipc_mini::config::stream_id_from_name(stream);
}

} // namespace

DeviceOpsPlugin::~DeviceOpsPlugin()
{
    stop();
}

bool DeviceOpsPlugin::start(const ipc_mini::core::ProtocolContext& context)
{
    device_ = context.device;
    if (!device_) {
        zn_warn("[device-ops] no device pipeline in context; skipping");
        return true;
    }

    zms_device_ops ops;
    std::memset(&ops, 0, sizeof(ops));
    ops.size = sizeof(ops);
    ops.user = this;
    ops.set_video_encoder = &DeviceOpsPlugin::cb_set_video_encoder;
    ops.get_video_encoder = &DeviceOpsPlugin::cb_get_video_encoder;
    ops.snapshot = &DeviceOpsPlugin::cb_snapshot;
    ops.reboot = &DeviceOpsPlugin::cb_reboot;
    ops.ptz = &DeviceOpsPlugin::cb_ptz;
    ops.audio_out = &DeviceOpsPlugin::cb_audio_out;
    if (zms_device_ops_register(&ops) != 0) {
        zn_warn("[device-ops] register failed");
        return false;
    }
    registered_ = true;
    zn_info("[device-ops] device command channel registered");

    if (context.detection_source) {
        detection_source_ = context.detection_source;
        detection_sub_ = context.detection_source->subscribe(
            [this](const ipc_mini::media::DetectionResult& result) {
                on_detection(result);
            });
    }
    return true;
}

void DeviceOpsPlugin::stop()
{
    if (detection_source_ && detection_sub_ != 0) {
        detection_source_->unsubscribe(detection_sub_);
    }
    detection_sub_ = 0;
    detection_source_.reset();
    if (registered_) {
        zms_device_ops_unregister();
        registered_ = false;
    }
    device_ = nullptr;
}

int DeviceOpsPlugin::cb_set_video_encoder(void* user, const char* stream,
                                          const zms_device_encoder_param* p)
{
    auto* self = static_cast<DeviceOpsPlugin*>(user);
    if (!self || !self->device_ || !p) {
        return -1;
    }
    const int sid = stream_id_of(stream);
    if (sid != 0 && sid != 1) {
        return -2;
    }
    ipc_mini::device::EncoderParams up;
    up.codec = p->codec;
    up.width = p->width;
    up.height = p->height;
    up.fps = p->fps;
    up.bitrate_kbps = p->bitrate_kbps;
    up.gov_length = p->gov_length;
    up.rc_mode = p->rc_mode;
    std::string err;
    const int rc = self->device_->set_encoder_params(kChannelId, sid, up, &err);
    if (rc != 0) {
        zn_warn("[device-ops] set_video_encoder stream=%s failed rc=%d (%s)", stream, rc,
                err.c_str());
    }
    return rc;
}

int DeviceOpsPlugin::cb_get_video_encoder(void* user, const char* stream,
                                          zms_device_encoder_param* out)
{
    auto* self = static_cast<DeviceOpsPlugin*>(user);
    if (!self || !self->device_ || !out) {
        return -1;
    }
    const int sid = stream_id_of(stream);
    if (sid != 0 && sid != 1) {
        return -2;
    }
    ipc_mini::device::EncoderParams cur;
    if (self->device_->get_encoder_params(kChannelId, sid, &cur) != 0) {
        return -1;
    }
    std::memset(out, 0, sizeof(*out));
    std::snprintf(out->codec, sizeof(out->codec), "%s", cur.codec.c_str());
    out->width = cur.width;
    out->height = cur.height;
    out->fps = cur.fps;
    out->bitrate_kbps = cur.bitrate_kbps;
    out->gov_length = cur.gov_length;
    std::snprintf(out->rc_mode, sizeof(out->rc_mode), "%s", cur.rc_mode.c_str());
    return 0;
}

int DeviceOpsPlugin::cb_snapshot(void* user, const char* stream, uint8_t** buf, size_t* len)
{
    auto* self = static_cast<DeviceOpsPlugin*>(user);
    if (!self || !self->device_ || !buf || !len) {
        return -1;
    }
    *buf = nullptr;
    *len = 0;
    int sid = stream_id_of(stream);
    if (sid < 0) {
        sid = 0;
    }
    std::vector<uint8_t> jpeg;
    if (!self->device_->snapshot_jpeg(kChannelId, sid, &jpeg) || jpeg.empty()) {
        return -1;
    }
    auto* out = static_cast<uint8_t*>(std::malloc(jpeg.size()));
    if (!out) {
        return -1;
    }
    std::memcpy(out, jpeg.data(), jpeg.size());
    *buf = out;
    *len = jpeg.size();
    return 0;
}

int DeviceOpsPlugin::cb_reboot(void* user)
{
    (void)user;
    zn_warn("[device-ops] reboot requested but not supported");
    return -2;
}

int DeviceOpsPlugin::cb_ptz(void* user, const char* stream, int pan, int tilt, int zoom)
{
    (void)user;
    (void)stream;
    (void)pan;
    (void)tilt;
    (void)zoom;
    return -2;
}

void DeviceOpsPlugin::on_detection(const ipc_mini::media::DetectionResult& result)
{
    bool human = false;
    bool vehicle = false;
    for (const auto& box : result.boxes) {
        /* YOLOv8 COCO 类别号：0=person；1/2/3/5/7 = bicycle/car/motorcycle/bus/truck */
        const std::string& label = box.label;
        if (box.class_id == 0 || label == "person" || label == "human") {
            human = true;
        } else if (box.class_id == 1 || box.class_id == 2 || box.class_id == 3 ||
                   box.class_id == 5 || box.class_id == 7 || label == "car" ||
                   label == "bus" || label == "truck" || label == "motorcycle" ||
                   label == "bicycle" || label == "vehicle") {
            vehicle = true;
        }
    }
    int type = ZMS_DEVICE_EVENT_MOTION;
    if (human) {
        type = ZMS_DEVICE_EVENT_HUMAN;
    } else if (vehicle) {
        type = ZMS_DEVICE_EVENT_VEHICLE;
    }
    const int state = result.boxes.empty() ? 0 : 1;

    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    /* 目标消失时把上一类别的 state 归零发一次，然后按 1s 节流上报活跃事件。 */
    if (state == 0) {
        if (last_state_ == 1 && last_type_ != 0) {
            zms_device_event ev;
            std::memset(&ev, 0, sizeof(ev));
            ev.type = last_type_;
            ev.state = 0;
            std::snprintf(ev.channel, sizeof(ev.channel), "main");
            zms_device_event_publish(&ev);
            last_state_ = 0;
        }
        return;
    }
    if (type == last_type_ && state == last_state_ && now - last_pub_ < kEventMinInterval) {
        return;
    }
    zms_device_event ev;
    std::memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.state = 1;
    std::snprintf(ev.channel, sizeof(ev.channel), "main");
    std::snprintf(ev.detail, sizeof(ev.detail), "count=%zu", result.boxes.size());
    zms_device_event_publish(&ev);
    last_type_ = type;
    last_state_ = 1;
    last_pub_ = now;
}


namespace {

/* G.711 A-law → linear → µ-law（设备扬声器只吃 G711U）。 */
int alaw2linear(uint8_t a)
{
    int t, seg;

    a ^= 0x55;
    t = (a & 0x0f) << 4;
    seg = (a & 0x70) >> 4;
    if (seg == 0) {
        t += 8;
    } else if (seg == 1) {
        t += 0x108;
    } else {
        t += 0x108;
        t <<= seg - 1;
    }
    return (a & 0x80) ? t : -t;
}

uint8_t linear2ulaw(int pcm)
{
    int sign = pcm < 0 ? 1 : 0;
    int mag = sign ? -pcm : pcm;
    int exponent = 7;
    int mantissa;

    if (mag > 32635) {
        mag = 32635;
    }
    mag += 0x84;
    for (int mask = 0x4000; (mag & mask) == 0 && exponent > 0; mask >>= 1, --exponent) {
    }
    mantissa = (mag >> (exponent + 3)) & 0x0f;
    return (uint8_t)~((sign << 7) | (exponent << 4) | mantissa);
}

} // namespace

int DeviceOpsPlugin::cb_audio_out(void* user, const char* stream, const char* codec,
                                  const uint8_t* data, size_t len)
{
    auto* self = static_cast<DeviceOpsPlugin*>(user);

    (void)stream;
    if (!self || !self->device_ || !data || len == 0) {
        return -1;
    }
    if (codec && (std::strcmp(codec, "G711A") == 0 || std::strcmp(codec, "PCMA") == 0)) {
        std::vector<uint8_t> ulaw(len);
        for (size_t i = 0; i < len; ++i) {
            ulaw[i] = linear2ulaw(alaw2linear(data[i]));
        }
        return self->device_->play_g711u(ulaw.data(), ulaw.size()) ? 0 : -1;
    }
    return self->device_->play_g711u(data, len) ? 0 : -1;
}

} // namespace zsmart::transport
