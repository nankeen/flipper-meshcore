// Derived from MeshCore src/Dispatcher.cpp, revision
// 0ec908371c9e3e6c9244edff323990cfcf794a88.
// https://github.com/meshcore-dev/MeshCore
// Copyright (c) 2025 Scott Powell / rippleradios.com. MIT; see license.txt.

#include "Dispatcher.h"

#if defined(MESH_PACKET_LOGGING) && MESH_PACKET_LOGGING && ARDUINO
#include <Arduino.h>
#endif

#include <math.h>

namespace mesh {

#define MAX_RX_DELAY_MILLIS 32000 // 32 seconds
#define MIN_TX_BUDGET_RESERVE_MS                                               \
  100 // min budget (ms) required before allowing next TX
#define MIN_TX_BUDGET_AIRTIME_DIV                                              \
  2 // require at least 1/N of estimated airtime as budget before TX

#ifndef NOISE_FLOOR_CALIB_INTERVAL
#define NOISE_FLOOR_CALIB_INTERVAL 2000 // 2 seconds
#endif

void Dispatcher::begin() {
  n_sent_flood = n_sent_direct = 0;
  n_recv_flood = n_recv_direct = 0;
  _err_flags = 0;
  const uint32_t now = nowMillis();
  radio_nonrx_start = now;
  next_tx_time = next_floor_calib_time = next_agc_reset_time = now;
  cad_busy = false;

  float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
  tx_budget_ms = static_cast<uint32_t>(getDutyCycleWindowMs() * duty_cycle);
  last_budget_update = now;

  _radio->begin();
  prev_isrecv_mode = _radio->isInRecvMode();
}

float Dispatcher::getAirtimeBudgetFactor() const { return 1.0; }

void Dispatcher::updateTxBudget() {
  const uint32_t now = nowMillis();
  const uint32_t elapsed = now - last_budget_update;

  float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
  uint32_t max_budget =
      static_cast<uint32_t>(getDutyCycleWindowMs() * duty_cycle);
  if (tx_budget_ms >= max_budget) {
    tx_budget_ms = max_budget;
    last_budget_update = now;
    return;
  }

  const uint32_t room = max_budget - tx_budget_ms;
  const float refill = elapsed * duty_cycle;
  if (refill >= room) {
    tx_budget_ms = max_budget;
    last_budget_update = now;
  } else if (refill >= 1.0f) {
    tx_budget_ms += static_cast<uint32_t>(refill);
    last_budget_update = now;
  }
}

int Dispatcher::calcRxDelay(float score, uint32_t air_time) const {
  const float delay = (powf(10.0f, 0.85f - score) - 1.0f) * air_time;
  if (!(delay > 0))
    return 0;
  if (delay >= MAX_RX_DELAY_MILLIS)
    return MAX_RX_DELAY_MILLIS;
  return static_cast<int>(delay);
}

uint32_t Dispatcher::getCADFailRetryDelay() const { return 200; }
uint32_t Dispatcher::getCADFailMaxDuration() const {
  return 4000; // 4 seconds
}

void Dispatcher::loop() {
  if (millisHasNowPassed(next_floor_calib_time)) {
    _radio->triggerNoiseFloorCalibrate(getInterferenceThreshold());
    _radio->setCADEnabled(getCADEnabled());
    next_floor_calib_time = futureMillis(NOISE_FLOOR_CALIB_INTERVAL);
  }
  _radio->loop();

  // check for radio 'stuck' in mode other than Rx
  bool is_recv = _radio->isInRecvMode();
  if (is_recv != prev_isrecv_mode) {
    prev_isrecv_mode = is_recv;
    if (!is_recv) {
      radio_nonrx_start = nowMillis();
    }
  }
  if (!is_recv && nowMillis() - radio_nonrx_start >
                      8000) { // radio has not been in Rx mode for 8 seconds!
    _err_flags |= ERR_EVENT_STARTRX_TIMEOUT;
  }

  if (outbound) { // waiting for outbound send to be completed
    if (_radio->isSendComplete()) {
      const uint32_t t = nowMillis() - outbound_start;
      total_air_time += t;
      // Serial.print("  airtime="); Serial.println(t);

      updateTxBudget();

      if (t > tx_budget_ms) {
        tx_budget_ms = 0;
      } else {
        tx_budget_ms -= t;
      }

      if (tx_budget_ms < MIN_TX_BUDGET_RESERVE_MS) {
        float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
        uint32_t needed = MIN_TX_BUDGET_RESERVE_MS - tx_budget_ms;
        next_tx_time = futureMillis(static_cast<int>(needed / duty_cycle));
      } else {
        next_tx_time = nowMillis();
      }

      _radio->onSendFinished();
      logTx(outbound, outbound->getRawLength());
      if (outbound->isRouteFlood()) {
        n_sent_flood++;
      } else {
        n_sent_direct++;
      }
      releasePacket(outbound); // return to pool
      outbound = NULL;
    } else if (millisHasNowPassed(outbound_expiry)) {
      MESH_DEBUG_PRINTLN(
          "%s Dispatcher::loop(): WARNING: outbound packed send timed out!",
          getLogDateTime());

      _radio->onSendFinished();
      logTxFail(outbound, outbound->getRawLength());

      releasePacket(outbound); // return to pool
      outbound = NULL;
    } else {
      return; // can't do any more radio activity until send is complete or
              // timed out
    }

    // going back into receive mode now...
    next_agc_reset_time = futureMillis(getAGCResetInterval());
  }

  if (getAGCResetInterval() > 0 && millisHasNowPassed(next_agc_reset_time)) {
    _radio->resetAGC();
    next_agc_reset_time = futureMillis(getAGCResetInterval());
  }

  // check inbound (delayed) queue
  {
    Packet *pkt = _mgr->getNextInbound(nowMillis());
    if (pkt) {
      processRecvPacket(pkt);
    }
  }
  checkRecv();
  checkSend();
}

bool Dispatcher::tryParsePacket(Packet *pkt, const uint8_t *raw, int len) {
  if (len < 2 || len > MAX_TRANS_UNIT ||
      !pkt->readFrom(raw, static_cast<uint8_t>(len))) {
    MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(): partial or corrupt packet "
                       "received, len=%d",
                       getLogDateTime(), len);
    return false;
  }
  return true;
}

void Dispatcher::checkRecv() {
  Packet *pkt;
  float score;
  uint32_t air_time;
  {
    uint8_t raw[MAX_TRANS_UNIT];
    int len = _radio->recvRaw(raw, sizeof(raw));
    if (len > 0 && len <= MAX_TRANS_UNIT) {
      logRxRaw(_radio->getLastSNR(), _radio->getLastRSSI(), raw, len);

      pkt = _mgr->allocNew();
      if (pkt == NULL) {
        MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(): WARNING: received "
                           "data, no unused packets available!",
                           getLogDateTime());
      } else {
        if (tryParsePacket(pkt, raw, len)) {
          const float snr = _radio->getLastSNR();
          const float quarter_db = snr * 4.0f;
          if (!(quarter_db >= INT8_MIN)) {
            pkt->_snr = INT8_MIN;
          } else if (quarter_db > INT8_MAX) {
            pkt->_snr = INT8_MAX;
          } else {
            pkt->_snr = static_cast<int8_t>(quarter_db);
          }
          score = _radio->packetScore(snr, len);
          air_time = _radio->getEstAirtimeFor(len);
          rx_air_time += air_time;
        } else {
          _mgr->free(pkt); // put back into pool
          pkt = NULL;
        }
      }
    } else {
      pkt = NULL;
    }
  }
  if (pkt) {
#if defined(MESH_PACKET_LOGGING) && MESH_PACKET_LOGGING && ARDUINO
    Serial.print(getLogDateTime());
    Serial.printf(": RX, len=%d (type=%d, route=%s, payload_len=%d) SNR=%d "
                  "RSSI=%d score=%d time=%d",
                  pkt->getRawLength(), pkt->getPayloadType(),
                  pkt->isRouteDirect() ? "D" : "F", pkt->payload_len,
                  (int)pkt->getSNR(), (int)_radio->getLastRSSI(),
                  (int)(score * 1000), air_time);

    uint8_t packet_hash[MAX_HASH_SIZE];
    char hash_hex[2 * MAX_HASH_SIZE + 1];
    pkt->calculatePacketHash(packet_hash);
    mesh::Utils::toHex(hash_hex, packet_hash, MAX_HASH_SIZE);
    Serial.print(" hash=");
    Serial.print(hash_hex);

    if (pkt->payload_len >= 2 &&
        (pkt->getPayloadType() == PAYLOAD_TYPE_PATH ||
         pkt->getPayloadType() == PAYLOAD_TYPE_REQ ||
         pkt->getPayloadType() == PAYLOAD_TYPE_RESPONSE ||
         pkt->getPayloadType() == PAYLOAD_TYPE_TXT_MSG)) {
      Serial.printf(" [%02X -> %02X]\n", (uint32_t)pkt->payload[1],
                    (uint32_t)pkt->payload[0]);
    } else {
      Serial.printf("\n");
    }
#endif
    logRx(pkt, pkt->getRawLength(), score); // hook for custom logging

    if (pkt->isRouteFlood()) {
      n_recv_flood++;

      int _delay = calcRxDelay(score, air_time);
      if (_delay < 50) {
        MESH_DEBUG_PRINTLN(
            "%s Dispatcher::checkRecv(), score delay below threshold (%d)",
            getLogDateTime(), _delay);
        processRecvPacket(
            pkt); // is below the score delay threshold, so process immediately
      } else {
        MESH_DEBUG_PRINTLN(
            "%s Dispatcher::checkRecv(), score delay is: %d millis",
            getLogDateTime(), _delay);
        if (_delay > MAX_RX_DELAY_MILLIS) {
          _delay = MAX_RX_DELAY_MILLIS;
        }
        _mgr->queueInbound(
            pkt, futureMillis(_delay)); // add to delayed inbound queue
      }
    } else {
      n_recv_direct++;
      processRecvPacket(pkt);
    }
  }
}

void Dispatcher::processRecvPacket(Packet *pkt) {
  DispatcherAction action = onRecvPacket(pkt);
  if (action == ACTION_RELEASE) {
    _mgr->free(pkt);
  } else if (action == ACTION_MANUAL_HOLD) {
    // sub-class is wanting to manually hold Packet instance, and call
    // releasePacket() at appropriate time
  } else { // ACTION_RETRANSMIT*
    uint8_t priority = (action >> 24) - 1;
    uint32_t _delay = action & 0xFFFFFF;

    sendPacket(pkt, priority, _delay);
  }
}

void Dispatcher::checkSend() {
  if (!millisHasNowPassed(next_tx_time))
    return;
  next_tx_time =
      nowMillis(); // don't let an expired deadline age past half a tick cycle
  if (_mgr->getOutboundCount(next_tx_time) == 0) {
    cad_busy = false;
    return;
  }

  updateTxBudget();

  uint32_t est_airtime = _radio->getEstAirtimeFor(MAX_TRANS_UNIT);
  if (tx_budget_ms < est_airtime / MIN_TX_BUDGET_AIRTIME_DIV) {
    float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
    uint32_t needed = est_airtime / MIN_TX_BUDGET_AIRTIME_DIV - tx_budget_ms;
    next_tx_time = futureMillis(static_cast<int>(needed / duty_cycle));
    return;
  }

  if (_radio->isReceiving()) {
    if (!cad_busy) {
      cad_busy = true;
      cad_busy_start = nowMillis();
    }

    if (nowMillis() - cad_busy_start > getCADFailMaxDuration()) {
      _err_flags |= ERR_EVENT_CAD_TIMEOUT;

      MESH_DEBUG_PRINTLN(
          "%s Dispatcher::checkSend(): CAD busy max duration reached!",
          getLogDateTime());
      // channel activity has gone on too long... (Radio might be in a bad
      // state) force the pending transmit below...
    } else {
      next_tx_time = futureMillis(getCADFailRetryDelay());
      return;
    }
  }
  cad_busy = false;

  outbound = _mgr->getNextOutbound(nowMillis());
  if (outbound) {
    uint8_t raw[MAX_TRANS_UNIT];
    const int len = outbound->writeTo(raw);
    if (len == 0) {
      MESH_DEBUG_PRINTLN("%s Dispatcher::checkSend(): invalid packet queued",
                         getLogDateTime());
      _mgr->free(outbound);
      outbound = NULL;
    } else {
      uint32_t max_airtime = _radio->getEstAirtimeFor(len) * 3 / 2;
      outbound_start = nowMillis();
      bool success = _radio->startSendRaw(raw, len);
      if (!success) {
        MESH_DEBUG_PRINTLN("%s Dispatcher::loop(): ERROR: send start failed!",
                           getLogDateTime());

        logTxFail(outbound, outbound->getRawLength());

        releasePacket(outbound); // return to pool
        outbound = NULL;
        return;
      }
      outbound_expiry = futureMillis(max_airtime);

#if defined(MESH_PACKET_LOGGING) && MESH_PACKET_LOGGING && ARDUINO
      Serial.print(getLogDateTime());
      Serial.printf(": TX, len=%d (type=%d, route=%s, payload_len=%d)", len,
                    outbound->getPayloadType(),
                    outbound->isRouteDirect() ? "D" : "F",
                    outbound->payload_len);
      if (outbound->payload_len >= 2 &&
          (outbound->getPayloadType() == PAYLOAD_TYPE_PATH ||
           outbound->getPayloadType() == PAYLOAD_TYPE_REQ ||
           outbound->getPayloadType() == PAYLOAD_TYPE_RESPONSE ||
           outbound->getPayloadType() == PAYLOAD_TYPE_TXT_MSG)) {
        Serial.printf(" [%02X -> %02X]\n", (uint32_t)outbound->payload[1],
                      (uint32_t)outbound->payload[0]);
      } else {
        Serial.printf("\n");
      }
#endif
    }
  }
}

Packet *Dispatcher::obtainNewPacket() {
  auto pkt = _mgr->allocNew();
  if (pkt == NULL) {
    _err_flags |= ERR_EVENT_FULL;
  } else {
    pkt->header = 0;
    pkt->payload_len = pkt->path_len = 0;
    pkt->transport_codes[0] = pkt->transport_codes[1] = 0;
    pkt->_snr = 0;
  }
  return pkt;
}

void Dispatcher::releasePacket(Packet *packet) { _mgr->free(packet); }

void Dispatcher::sendPacket(Packet *packet, uint8_t priority,
                            uint32_t delay_millis) {
  if (packet->path_len > UINT8_MAX ||
      !Packet::isValidPathLen(packet->path_len) ||
      packet->payload_len > MAX_PACKET_PAYLOAD || delay_millis > INT32_MAX) {
    MESH_DEBUG_PRINTLN("%s Dispatcher::sendPacket(): invalid packet or delay",
                       getLogDateTime());
    _mgr->free(packet);
  } else {
    _mgr->queueOutbound(packet, priority, nowMillis() + delay_millis);
  }
}

// A deadline is due at equality and in the following half of the 32-bit tick
// cycle.
bool Dispatcher::millisHasNowPassed(unsigned long timestamp) const {
  return nowMillis() - static_cast<uint32_t>(timestamp) < 0x80000000u;
}

unsigned long Dispatcher::futureMillis(int millis_from_now) const {
  return nowMillis() + static_cast<uint32_t>(millis_from_now);
}

} // namespace mesh