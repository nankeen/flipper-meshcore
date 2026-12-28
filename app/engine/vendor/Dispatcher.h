// Derived from MeshCore src/Dispatcher.h, revision
// 0ec908371c9e3e6c9244edff323990cfcf794a88.
// https://github.com/meshcore-dev/MeshCore
// Copyright (c) 2025 Scott Powell / rippleradios.com. MIT; see license.txt.

#pragma once
#pragma GCC system_header

#include "Identity.h"
#include "MeshCore.h"
#include "Packet.h"
#include "Utils.h"
#include <string.h>

namespace mesh {

/**
 * \brief  Abstraction of local/volatile clock with Millisecond granularity.
 * The dispatcher uses the low 32 bits, including on hosts with 64-bit unsigned
 * long.
 */
class MillisecondClock {
public:
  virtual unsigned long getMillis() = 0;
};

/**
 * \brief  Abstraction of this device's packet radio.
 */
class Radio {
public:
  virtual void begin() {}

  /**
   * \brief  polls for incoming raw packet.
   * \param  bytes  destination to store incoming raw packet.
   * \param  sz   maximum packet size allowed.
   * \returns 0 if no incoming data, otherwise length of complete packet
   * received.
   */
  virtual int recvRaw(uint8_t *bytes, int sz) = 0;

  /**
   * \returns  estimated transmit air-time needed for packet of 'len_bytes', in
   * milliseconds.
   */
  virtual uint32_t getEstAirtimeFor(int len_bytes) = 0;

  virtual float packetScore(float snr, int packet_len) = 0;

  /**
   * \brief  starts the raw packet send. (no wait)
   * \param  bytes   the raw packet data, valid only until this call returns
   * \param  len  the length in bytes
   * \returns true if successfully started
   */
  virtual bool startSendRaw(const uint8_t *bytes, int len) = 0;

  /**
   * \returns true if the previous 'startSendRaw()' completed successfully.
   */
  virtual bool isSendComplete() = 0;

  /**
   * \brief  a hook for doing any necessary clean up after transmit.
   */
  virtual void onSendFinished() = 0;

  /**
   * \brief  do any processing needed on each loop cycle
   */
  virtual void loop() {}

  virtual int getNoiseFloor() const { return 0; }

  virtual void triggerNoiseFloorCalibrate(int threshold) {}

  virtual void setCADEnabled(bool enable) {}

  virtual void resetAGC() {}

  virtual bool isInRecvMode() const = 0;

  /**
   * \returns  true if the radio is currently mid-receive of a packet.
   */
  virtual bool isReceiving() { return false; }

  virtual float getLastRSSI() const { return 0; }
  virtual float getLastSNR() const { return 0; }
};

/**
 * \brief  An abstraction for managing instances of Packets (eg. in a static
 * pool), and for managing the outbound packet queue. Queue methods take
 * ownership; getNext methods remove and return due packets. Deadlines are
 * 32-bit millisecond ticks, compared modulo wrap (within half a cycle).
 */
class PacketManager {
public:
  virtual Packet *allocNew() = 0;
  virtual void free(Packet *packet) = 0;

  virtual void queueOutbound(Packet *packet, uint8_t priority,
                             uint32_t scheduled_for) = 0;
  virtual Packet *getNextOutbound(uint32_t now) = 0; // by priority
  virtual int getOutboundCount(uint32_t now) const = 0;
  virtual int getOutboundTotal() const = 0;
  virtual int getFreeCount() const = 0;
  virtual Packet *getOutboundByIdx(int i) = 0;
  virtual Packet *removeOutboundByIdx(int i) = 0;
  virtual void queueInbound(Packet *packet, uint32_t scheduled_for) = 0;
  virtual Packet *getNextInbound(uint32_t now) = 0;
};

typedef uint32_t DispatcherAction;

#define ACTION_RELEASE (0)
#define ACTION_MANUAL_HOLD (1)
#define ACTION_RETRANSMIT(pri) (((uint32_t)1 + (pri)) << 24)
#define ACTION_RETRANSMIT_DELAYED(pri, _delay)                                 \
  ((((uint32_t)1 + (pri)) << 24) | (_delay))

#define ERR_EVENT_FULL (1 << 0)
#define ERR_EVENT_CAD_TIMEOUT (1 << 1)
#define ERR_EVENT_STARTRX_TIMEOUT (1 << 2)
#define ERR_EVENT_DIAG1 (1 << 8) // role-specific error flag

/**
 * \brief  The low-level task that manages detecting incoming Packets, and the
 * queueing and scheduling of outbound Packets.
 */
class Dispatcher {
  Packet *outbound; // current outbound packet
  uint32_t outbound_expiry, outbound_start, total_air_time, rx_air_time;
  uint32_t next_tx_time;
  uint32_t cad_busy_start;
  uint32_t radio_nonrx_start;
  uint32_t next_floor_calib_time, next_agc_reset_time;
  bool cad_busy;
  bool prev_isrecv_mode;
  uint32_t n_sent_flood, n_sent_direct;
  uint32_t n_recv_flood, n_recv_direct;
  uint32_t tx_budget_ms;
  uint32_t last_budget_update;

  uint32_t nowMillis() const { return static_cast<uint32_t>(_ms->getMillis()); }
  void processRecvPacket(Packet *pkt);
  void updateTxBudget();

protected:
  PacketManager *_mgr;
  Radio *_radio;
  MillisecondClock *_ms;
  uint16_t _err_flags;

  Dispatcher(Radio &radio, MillisecondClock &ms, PacketManager &mgr)
      : outbound(nullptr), outbound_expiry(0), outbound_start(0),
        total_air_time(0), rx_air_time(0), next_tx_time(0), cad_busy_start(0),
        radio_nonrx_start(0), next_floor_calib_time(0), next_agc_reset_time(0),
        cad_busy(false), prev_isrecv_mode(true), n_sent_flood(0),
        n_sent_direct(0), n_recv_flood(0), n_recv_direct(0), tx_budget_ms(0),
        last_budget_update(0), _mgr(&mgr), _radio(&radio), _ms(&ms),
        _err_flags(0) {}

  virtual DispatcherAction onRecvPacket(Packet *pkt) = 0;

  virtual void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) {
  } // custom hook

  virtual void logRx(Packet *packet, int len, float score) {
  } // hooks for custom logging
  virtual void logTx(Packet *packet, int len) {}
  virtual void logTxFail(Packet *packet, int len) {}
  virtual const char *getLogDateTime() { return ""; }

  virtual float getAirtimeBudgetFactor() const;
  virtual int calcRxDelay(float score, uint32_t air_time) const;
  virtual uint32_t getCADFailRetryDelay() const;
  virtual uint32_t getCADFailMaxDuration() const;
  virtual int getInterferenceThreshold() const {
    return 0;
  } // disabled by default
  virtual bool getCADEnabled() const {
    return false;
  } // hardware CAD disabled by default
  virtual int getAGCResetInterval() const { return 0; } // disabled by default
  virtual unsigned long getDutyCycleWindowMs() const { return 3600000; }

public:
  void begin();
  void loop();

  Packet *obtainNewPacket();
  void releasePacket(Packet *packet);
  // Takes ownership, including when the packet or delay is invalid.
  void sendPacket(Packet *packet, uint8_t priority, uint32_t delay_millis = 0);

  unsigned long getTotalAirTime() const { return total_air_time; }
  unsigned long getReceiveAirTime() const { return rx_air_time; }
  unsigned long getRemainingTxBudget() const { return tx_budget_ms; }
  uint32_t getNumSentFlood() const { return n_sent_flood; }
  uint32_t getNumSentDirect() const { return n_sent_direct; }
  uint32_t getNumRecvFlood() const { return n_recv_flood; }
  uint32_t getNumRecvDirect() const { return n_recv_direct; }
  void resetStats() {
    n_sent_flood = n_sent_direct = n_recv_flood = n_recv_direct = 0;
    _err_flags = 0;
  }

  // helper methods
  bool millisHasNowPassed(unsigned long timestamp) const;
  unsigned long futureMillis(int millis_from_now) const;

  bool tryParsePacket(Packet *pkt, const uint8_t *raw, int len);

private:
  void checkRecv();
  void checkSend();
};

} // namespace mesh
