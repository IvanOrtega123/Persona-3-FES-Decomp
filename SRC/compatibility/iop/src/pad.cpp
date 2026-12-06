#include "p3fes/iop/pad.hpp"

#include <algorithm>
#include <string>

namespace p3fes::iop {
namespace {

// libpad command numbers ("new" protocol, ps2sdk libpad.c).
constexpr std::uint32_t kPadOpen = 0x01, kPadSetMainMode = 0x06, kPadGetButtonMask = 0x09, kPadSetButtonInfo = 0x0A,
                        kPadGetPortMax = 0x0C, kPadGetSlotMax = 0x0D, kPadClose = 0x0E, kPadEnd = 0x0F, kPadInit = 0x10, kPadGetModVersion = 0x12;

// pad_data_new field offsets (128-byte record).
constexpr std::uint32_t kOffData = 0x00, kOffModeTable = 0x50, kOffFrame = 0x58, kOffFindPadRetries = 0x5C,
                        kOffLength = 0x60, kOffModeConfig = 0x64, kOffModeCurId = 0x65, kOffModel = 0x66,
                        kOffButtonDataReady = 0x67, kOffNrOfModes = 0x68, kOffModeCurOffs = 0x69,
                        kOffNrOfActuators = 0x6A, kOffLock = 0x6E, kOffState = 0x70, kOffReqState = 0x71,
                        kOffCurrentTask = 0x72;
constexpr std::uint32_t kRecordSize = 0x80;

constexpr std::uint8_t kStateDisconnect = 0, kStateStable = 6;
constexpr std::uint8_t kReqComplete = 0;
constexpr std::uint16_t kTypeDigital = 4, kTypeDualShock = 7; // PAD_TYPE_* in libpad.h

} // namespace

RpcResult PadManager::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    if (id_ != kServerPad1) return {RpcStatus::Unimplemented, "no call on the second pad server is known"};
    if (c.function != 1) return {RpcStatus::Unimplemented, "unknown pad RPC function"};
    if (c.sendSize < 0x18 || c.recvAddr == 0 || c.recvSize < 0x18)
        return {RpcStatus::Unimplemented, "pad call with an unexpected buffer size " + std::to_string(c.sendSize)};

    // The IOP answers with its copy of the 128-byte command buffer, results patched in.
    std::vector<std::uint8_t> buf(std::min<std::uint32_t>(c.sendSize, 128u));
    ee.readBytes(c.sendAddr, buf);
    auto word = [&](std::uint32_t off) {
        return static_cast<std::uint32_t>(buf[off]) | (static_cast<std::uint32_t>(buf[off + 1]) << 8) |
               (static_cast<std::uint32_t>(buf[off + 2]) << 16) | (static_cast<std::uint32_t>(buf[off + 3]) << 24);
    };
    auto set = [&](std::uint32_t off, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) buf[off + i] = static_cast<std::uint8_t>(v >> (8 * i));
    };
    const std::uint32_t cmd = word(0);
    const std::uint32_t port = word(4);
    const bool connected = port == 0 && word(8) == 0;

    switch (cmd) {
    case kPadInit: set(12, 1); break; // statBuf (word 16) is not used by the "new" library
    case kPadEnd: set(12, 1); break;
    // Module version: the game's PADMAN.IRX value is not known yet; 0x400 is what the Play!
    // emulator's padman HLE answers (open item, docs/iop-hle.md).
    case kPadGetModVersion: set(12, 0x400); break;
    case kPadGetPortMax: set(12, 2); break;
    case kPadGetSlotMax: set(12, port < 2 ? 1u : 0u); break;
    case kPadOpen: {
        if (port >= 2) {
            set(12, 0);
            break;
        }
        ports_[port] = Port{true, word(16) & 0x01FFFFFFu, 0, false};
        set(12, 1);
        set(20, 0); // padBuf: IOP-side buffer, unused by the new library
        break;
    }
    case kPadClose:
        if (port < 2) ports_[port].open = false;
        set(12, 1);
        break;
    case kPadSetMainMode: { // { cmd, port, slot, mode, lock } -> result at word 20
        // The lock only stops the user's ANALOG button; software may still change the mode.
        if (!connected) {
            set(20, 0);
            break;
        }
        modeId_ = word(12) == 1 ? 0x73 : 0x41;
        modeLocked_ = word(16) == 3; // PAD_MMODE_LOCK
        ports_[0].requestPending = true;
        set(20, 1);
        break;
    }
    case kPadGetButtonMask: set(12, connected ? 0x3FFFFu : 0u); break; // all buttons pressure-capable
    case kPadSetButtonInfo: { // { cmd, port, slot, info } -> result at word 16
        if (!connected || modeId_ == 0x41) {
            set(16, 0);
            break;
        }
        modeId_ = word(12) != 0 ? 0x79 : 0x73;
        ports_[0].requestPending = true;
        set(16, 1);
        break;
    }
    default:
        return {RpcStatus::Unimplemented, "pad command " + std::to_string(cmd) + " not implemented in the HLE"};
    }
    ee.writeBytes(c.recvAddr, std::span<const std::uint8_t>(buf.data(), std::min<std::size_t>(buf.size(), c.recvSize)));
    return {};
}

void PadManager::vblank(runtime::GuestMemory& ee)
{
    for (std::size_t p = 0; p < ports_.size(); ++p) {
        auto& port = ports_[p];
        if (!port.open) continue;
        // Double buffer: overwrite the older record, the EE reads the one with the higher frame.
        const std::uint32_t f0 = ee.load32(port.area + kOffFrame);
        const std::uint32_t f1 = ee.load32(port.area + kRecordSize + kOffFrame);
        const std::uint32_t rec = port.area + (f0 <= f1 ? 0 : kRecordSize);
        port.frame = std::max(f0, f1) + 1;

        std::array<std::uint8_t, kRecordSize> r{};
        std::fill(r.begin() + kOffData, r.begin() + kOffData + 32, std::uint8_t{0xFF});
        if (p == 0) {
            // Controller response: 0x00 ok, mode id, buttons (active low), sticks, pressures.
            const std::uint16_t btn = static_cast<std::uint16_t>(~input_.buttons);
            const std::uint32_t len = 2u + 2u * (modeId_ & 0x0Fu);
            std::array<std::uint8_t, 20> d{};
            d[0] = 0x00;
            d[1] = modeId_;
            d[2] = static_cast<std::uint8_t>(btn); // padButtonStatus.btns, little-endian u16
            d[3] = static_cast<std::uint8_t>(btn >> 8);
            d[4] = input_.rightX;
            d[5] = input_.rightY;
            d[6] = input_.leftX;
            d[7] = input_.leftY;
            std::copy(input_.pressure.begin(), input_.pressure.end(), d.begin() + 8);
            std::copy(d.begin(), d.begin() + len, r.begin() + kOffData);
            r[kOffLength] = static_cast<std::uint8_t>(len);
            r[kOffModeTable + 0] = static_cast<std::uint8_t>(kTypeDigital);
            r[kOffModeTable + 2] = static_cast<std::uint8_t>(kTypeDualShock);
            r[kOffModeConfig] = 2; // the pad accepts configuration commands
            r[kOffModeCurId] = modeId_;
            r[kOffModel] = 3; // DualShock 2 (value from libpad's "1, 2 or 3" comment; unconfirmed)
            r[kOffButtonDataReady] = 1;
            r[kOffNrOfModes] = 2;
            r[kOffModeCurOffs] = modeId_ == 0x41 ? 0 : 1;
            r[kOffNrOfActuators] = 0;
            r[kOffLock] = modeLocked_ ? 3 : 0;
            r[kOffState] = kStateStable;
            r[kOffReqState] = kReqComplete;
            r[kOffCurrentTask] = 1;
            port.requestPending = false;
        } else {
            r[kOffState] = kStateDisconnect;
            r[kOffReqState] = kReqComplete;
        }
        for (int i = 0; i < 4; ++i) r[kOffFrame + i] = static_cast<std::uint8_t>(port.frame >> (8 * i));
        r[kOffFindPadRetries] = 0;
        ee.writeBytes(rec, r);
    }
}

} // namespace p3fes::iop
