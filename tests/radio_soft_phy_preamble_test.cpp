/// @file radio_soft_phy_preamble_test.cpp
/// @brief Unit conversion of the TX preamble length for the software-PHY radios.
///
/// Regression cover for GitHub issue #16 ("Pairing with Somfy RS100 io does not work").
///
/// Every caller and tuning knob in this project states preamble lengths in *bytes*, which is the
/// unit the SX1276's RegPreambleMsb/Lsb register takes (radio_sx1276.cpp writes it straight
/// through). The SX126x and LR11xx GFSK SetPacketParams preamble field is a *bit* count instead,
/// so both software-PHY drivers must multiply by 8 on the way out. Before that conversion existed
/// every frame those two chips transmitted carried an 8x too short preamble — long enough for the
/// long-preamble frames (0x28 discovery, 0x31 key-init) to be heard after a couple of retries, but
/// not for the response-preamble frames (0x32 key transfer, 0x3D challenge response), which no
/// device ever answered.
///
/// These tests assert the conversion at both levels: the shared helper, and the actual
/// SetPacketParams bytes each driver puts on the SPI bus for a TX.

#include "radio_lr1121.h"
#include "radio_sx1262.h"
#include "radio_soft_phy_driver_base.h"
#include "tuning_config.h"

#include "test_helpers.h"
#include "stubs/radio_test_common.h"
#include "stubs/scripted_spi.h"

#include <gtest/gtest.h>

using namespace esphome::home_io_control;

namespace {

/// Exposes the protected TX packet-param entry point so a test can drive exactly one call
/// and inspect what reached the bus, without running the whole send_packet() flow (which
/// blocks waiting for a TX_DONE IRQ that never arrives in a host test).
class TxParamsProbeSX1262 : public RadioSX1262 {
 public:
  using RadioSX1262::RadioSX1262;
  void probe_set_tx_packet_params(uint16_t preamble_bytes, uint8_t payload_len) {
    this->set_tx_packet_params(preamble_bytes, payload_len);
  }
};

class TxParamsProbeLR1121 : public RadioLR1121 {
 public:
  using RadioLR1121::RadioLR1121;
  void probe_set_tx_packet_params(uint16_t preamble_bytes, uint8_t payload_len) {
    this->set_tx_packet_params(preamble_bytes, payload_len);
  }
};

/// Pull the 16-bit preamble length back out of a recorded SetPacketParams transaction.
/// @param transaction Recorded SPI bytes, opcode included.
/// @param opcode_len Opcode width in bytes (1 for SX1262, 2 for LR1121).
uint16_t preamble_field(const std::vector<uint8_t> &transaction, size_t opcode_len) {
  EXPECT_GE(transaction.size(), opcode_len + 2) << "SetPacketParams must carry its 9 parameter bytes";
  return static_cast<uint16_t>((transaction[opcode_len] << 8) | transaction[opcode_len + 1]);
}

}  // namespace

// ============================================================================
// Shared helper
// ============================================================================

TEST(SoftPhyPreamble, ConvertsBytesToBits) {
  EXPECT_EQ(soft_phy_preamble_bits(SHORT_PREAMBLE), 64u) << "the protocol's 8-byte short preamble is 64 bits";
  EXPECT_EQ(soft_phy_preamble_bits(LONG_PREAMBLE), 8192u) << "the 1024-byte wake-up preamble is 8192 bits";
  EXPECT_EQ(soft_phy_preamble_bits(SX1262_RESPONSE_PREAMBLE), 512u);
  EXPECT_EQ(soft_phy_preamble_bits(LR1121_RESPONSE_PREAMBLE), 512u);
  EXPECT_EQ(soft_phy_preamble_bits(0), 0u);
}

TEST(SoftPhyPreamble, SaturatesAtTheFieldWidth) {
  // 8191 bytes is the largest value that still fits the chips' 16-bit bit-count field; anything
  // above must clamp rather than wrap around to a near-zero preamble.
  EXPECT_EQ(soft_phy_preamble_bits(8191), 65528u);
  EXPECT_EQ(soft_phy_preamble_bits(8192), 65535u);
  EXPECT_EQ(soft_phy_preamble_bits(65535), 65535u);
}

// ============================================================================
// SX1262
// ============================================================================

TEST(RadioSX1262Preamble, TxPacketParamsCarryBitsNotBytes) {
  ScriptedSpi spi;
  MockPin rst, dio1, busy(false);
  TxParamsProbeSX1262 radio(&spi, &rst, &dio1, &busy, 0, 0);

  radio.probe_set_tx_packet_params(SX1262_RESPONSE_PREAMBLE, 34);

  int idx = -1;
  for (size_t i = 0; i < spi.transactions().size(); i++) {
    if (!spi.transactions()[i].empty() && spi.transactions()[i][0] == SX1262_SET_PACKET_PARAMS) {
      idx = static_cast<int>(i);
      break;
    }
  }
  ASSERT_GE(idx, 0) << "set_tx_packet_params must issue SetPacketParams";
  const auto &pp = spi.transactions()[idx];
  ASSERT_EQ(pp.size(), 10u) << "opcode(1) + 9 packet-param bytes";
  EXPECT_EQ(preamble_field(pp, 1), soft_phy_preamble_bits(SX1262_RESPONSE_PREAMBLE))
      << "SX1262 SetPacketParams takes the GFSK preamble in bits; a raw byte count is 8x too short "
         "(GitHub issue #16)";
  EXPECT_EQ(pp[7], 34u) << "payload length field must be passed through unchanged";
}

TEST(RadioSX1262Preamble, LongPreambleIsNotTruncated) {
  ScriptedSpi spi;
  MockPin rst, dio1, busy(false);
  TxParamsProbeSX1262 radio(&spi, &rst, &dio1, &busy, 0, 0);

  radio.probe_set_tx_packet_params(LONG_PREAMBLE, 11);

  int idx = -1;
  for (size_t i = 0; i < spi.transactions().size(); i++) {
    if (!spi.transactions()[i].empty() && spi.transactions()[i][0] == SX1262_SET_PACKET_PARAMS) {
      idx = static_cast<int>(i);
      break;
    }
  }
  ASSERT_GE(idx, 0);
  EXPECT_EQ(preamble_field(spi.transactions()[idx], 1), 8192u)
      << "the wake-up preamble must reach the chip as 1024 bytes' worth of bits, not 128 bytes'";
}

// ============================================================================
// LR1121
// ============================================================================

TEST(RadioLR1121Preamble, TxPacketParamsCarryBitsNotBytes) {
  ScriptedSpi spi;
  MockPin rst, irq, busy(false);
  TxParamsProbeLR1121 radio(&spi, &rst, &irq, &busy, 17, 0x07);

  radio.probe_set_tx_packet_params(LR1121_RESPONSE_PREAMBLE, 34);

  int idx = spi.find_opcode(LR1121_CMD_SET_PACKET_PARAMS);
  ASSERT_GE(idx, 0) << "set_tx_packet_params must issue SetPacketParams";
  const auto &pp = spi.transactions()[idx];
  ASSERT_EQ(pp.size(), 11u) << "opcode(2) + 9 packet-param bytes";
  EXPECT_EQ(preamble_field(pp, 2), soft_phy_preamble_bits(LR1121_RESPONSE_PREAMBLE))
      << "LR11xx SetPacketParams takes the GFSK preamble in bits, same as the SX126x";
  EXPECT_EQ(pp[8], 34u) << "payload length field must be passed through unchanged";
}
