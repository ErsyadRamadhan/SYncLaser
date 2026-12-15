#pragma once

#include <cstdint>
#include <cstddef>
#include "../common/laser_types.hpp"

namespace laserbridge {

constexpr uint32_t LASERBRIDGE_MAGIC = 0x4C535242; // 'LSRB'
constexpr uint16_t LASERBRIDGE_PROTOCOL_VERSION_V1 = 0x0100;
constexpr uint16_t LASERBRIDGE_PROTOCOL_VERSION = 2;
constexpr size_t MAX_POINTS_PER_PACKET = 4096;
constexpr uint16_t LASERBRIDGE_DEFAULT_DATA_PORT = 9022;
constexpr uint16_t LASERBRIDGE_DEFAULT_CONTROL_PORT = 9023;

enum class PacketType : uint8_t {
    FRAME         = 1,
    CONFIG_SYNC   = 2,
    TELEMETRY     = 3,
    CONTROL_CMD   = 4,
    PREVIEW_FRAME = 5,
    HEARTBEAT     = 6
};

enum PacketFlags : uint8_t {
    PACKET_FLAG_ARMED        = 0x01,
    PACKET_FLAG_BLACKOUT     = 0x02,
    PACKET_FLAG_STATIC_GUARD = 0x04
};

enum WirePointFlags : uint8_t {
    WIRE_PT_LIT    = 0x01, // 1 = lit, 0 = blanked (backward compatible with v1 status bit 0)
    WIRE_PT_DWELL  = 0x02,
    WIRE_PT_CORNER = 0x04,
    WIRE_PT_SPARK  = 0x08
};

enum class ControlCommandType : uint8_t {
    ARM            = 1,
    DISARM         = 2,
    BLACKOUT_ON    = 3,
    BLACKOUT_OFF   = 4,
    FIRE_SWEEP     = 5,
    ZONE_SELECT    = 6,
    MODE_SELECT    = 7,
    PARAM_OVERRIDE = 8,
    RESET_TRIGGERS = 9
};

enum class PreviewPixelFormat : uint8_t {
    RGB24  = 1,
    RGBA32 = 2,
    MASK8  = 3
};

// Lossless conversion between internal LaserPoint::flags and wire flags
inline uint8_t encodeWirePointFlags(uint8_t laser_point_flags) {
    uint8_t wf = 0;
    if ((laser_point_flags & POINT_BLANKED) == 0) wf |= WIRE_PT_LIT;
    if ((laser_point_flags & POINT_DWELL) != 0)   wf |= WIRE_PT_DWELL;
    if ((laser_point_flags & POINT_CORNER) != 0)  wf |= WIRE_PT_CORNER;
    if ((laser_point_flags & POINT_SPARK) != 0)   wf |= WIRE_PT_SPARK;
    return wf;
}

inline uint8_t decodeWirePointFlags(uint8_t wire_flags) {
    uint8_t pf = 0;
    if ((wire_flags & WIRE_PT_LIT) == 0)    pf |= POINT_BLANKED;
    if ((wire_flags & WIRE_PT_DWELL) != 0)  pf |= POINT_DWELL;
    if ((wire_flags & WIRE_PT_CORNER) != 0) pf |= POINT_CORNER;
    if ((wire_flags & WIRE_PT_SPARK) != 0)  pf |= POINT_SPARK;
    return pf;
}

#pragma pack(push, 1)

// Standard wire point record (8 bytes, backward-compatible with v1)
struct PangolinWirePoint {
    int16_t x;       // -32768 to +32767
    int16_t y;       // -32768 to +32767
    uint8_t r;       // 0 to 255
    uint8_t g;       // 0 to 255
    uint8_t b;       // 0 to 255
    union {
        uint8_t status; // Legacy v1 alias: Bit 0 = lit(1)/blank(0)
        uint8_t flags;  // Protocol v2: WirePointFlags (bit0=lit, bit1=dwell, bit2=corner, bit3=spark)
    };
};

// Legacy Protocol v1 header (36 bytes) for backward-compatible decoding
struct LaserPacketHeaderV1 {
    uint32_t magic;
    uint16_t version;        // 0x0100
    uint16_t zone_index;
    uint32_t frame_index;
    uint64_t timestamp_us;
    uint16_t point_count;
    uint16_t scan_rate_kpps;
    float    intensity;
    uint8_t  flags;
    uint8_t  reserved[7];
};

// Protocol v2 frame datagram header (64 bytes)
struct LaserPacketHeader {
    uint32_t magic;              // 'LSRB' = 0x4C535242
    uint16_t version;            // LASERBRIDGE_PROTOCOL_VERSION (2)
    uint8_t  packet_type;        // PacketType::FRAME (1)
    uint8_t  active_zone_count;  // 1..16
    uint16_t zone_index;         // Primary zone 1..32
    uint8_t  active_zones[16];   // Multi-zone targets (1-based)
    uint32_t frame_index;        // Monotonic frame index
    uint64_t timestamp_us;       // monotonicNowUs() steady_clock epoch
    uint16_t point_count;        // Number of PangolinWirePoint records following
    uint16_t scan_rate_kpps;     // Requested kpps
    float    intensity;          // 0.0 to 1.0
    uint8_t  flags;              // PacketFlags: bit0=armed, bit1=blackout, bit2=static_guard
    uint8_t  mode;               // OperationalMode enum value
    uint16_t source_width;       // Resolume source width
    uint16_t source_height;      // Resolume source height
    uint8_t  reserved[12];       // Alignment padding to 64 bytes
};

// Control command datagram (Desktop Studio <-> FFGL plugin / Bridge Server)
struct ControlCommandPacket {
    uint32_t magic;              // 'LSRB'
    uint16_t version;            // LASERBRIDGE_PROTOCOL_VERSION (2)
    uint8_t  packet_type;        // PacketType::CONTROL_CMD (4)
    uint8_t  command;            // ControlCommandType
    uint32_t seq;                // Monotonic sequence number
    uint64_t timestamp_us;       // monotonicNowUs()
    uint16_t target_zone;        // Zone index (1..32) for ZONE_SELECT
    uint16_t param_id;           // FFGL parameter index for PARAM_OVERRIDE
    float    param_value;        // Normalized or scalar value
    uint8_t  zones[16];          // Optional multi-zone list
    uint8_t  zone_count;         // 0..16
    uint8_t  reserved[7];
};

// Downscaled live Resolume preview image packet (single UDP datagram, e.g. 120x68 RGB24 = 24,480 B)
struct PreviewFrameHeader {
    uint32_t magic;              // 'LSRB'
    uint16_t version;            // LASERBRIDGE_PROTOCOL_VERSION (2)
    uint8_t  packet_type;        // PacketType::PREVIEW_FRAME (5)
    uint8_t  pixel_format;       // PreviewPixelFormat (1=RGB24, 2=RGBA32, 3=MASK8)
    uint32_t frame_index;
    uint64_t timestamp_us;       // monotonicNowUs()
    uint16_t width;              // Default 120 (fits comfortably under 64KB UDP limit)
    uint16_t height;             // Default 68
    uint32_t payload_bytes;      // width * height * bpp
    uint8_t  reserved[4];
};

// Telemetry packet header (followed by TelemetrySnapshot bytes)
struct TelemetryPacketHeader {
    uint32_t magic;              // 'LSRB'
    uint16_t version;            // LASERBRIDGE_PROTOCOL_VERSION (2)
    uint8_t  packet_type;        // PacketType::TELEMETRY (3)
    uint8_t  reserved0;
    uint32_t seq;
    uint64_t timestamp_us;       // monotonicNowUs()
    uint32_t payload_bytes;      // sizeof(TelemetrySnapshot)
};

// Config sync packet header (followed by UTF-8 JSON config payload)
struct ConfigSyncHeader {
    uint32_t magic;              // 'LSRB'
    uint16_t version;            // LASERBRIDGE_PROTOCOL_VERSION (2)
    uint8_t  packet_type;        // PacketType::CONFIG_SYNC (2)
    uint8_t  encoding;           // 1 = UTF-8 JSON
    uint32_t seq;
    uint64_t timestamp_us;       // monotonicNowUs()
    uint32_t payload_bytes;
};

// Heartbeat / liveness probe
struct HeartbeatPacket {
    uint32_t magic;              // 'LSRB'
    uint16_t version;            // LASERBRIDGE_PROTOCOL_VERSION (2)
    uint8_t  packet_type;        // PacketType::HEARTBEAT (6)
    uint8_t  sender_role;        // 1 = FFGL plugin, 2 = Desktop Studio, 3 = Bridge Server
    uint32_t seq;
    uint64_t timestamp_us;       // monotonicNowUs()
    uint16_t reply_port;         // Sender's listening port for bidirectional control
    uint16_t flags;              // Bit 0 = armed, Bit 1 = blackout
};

#pragma pack(pop)

static_assert(sizeof(PangolinWirePoint) == 8, "PangolinWirePoint must be 8 bytes");
static_assert(sizeof(LaserPacketHeaderV1) == 36, "LaserPacketHeaderV1 must be 36 bytes");
static_assert(sizeof(LaserPacketHeader) == 64, "LaserPacketHeader v2 must be 64 bytes");
static_assert(sizeof(PreviewFrameHeader) == 32, "PreviewFrameHeader must be 32 bytes");

} // namespace laserbridge
