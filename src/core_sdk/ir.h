#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief Infrared sending and receiving.
 */

#define BRUCE_IR_DEFAULT_FREQUENCY_HZ 38000u
#define BRUCE_IR_MAX_RAW_TIMINGS 512u

typedef enum {
    IR_CODE_PARSED_VALUE,
    IR_CODE_PARSED_ADDRESS,
    IR_CODE_RAW,
} bruce_ir_code_type_t;

/**
 * @brief A parsed or raw IR-library record.
 *
 * `IR_CODE_PARSED_VALUE` uses `protocol`, `value`, and `bits`.
 * `IR_CODE_PARSED_ADDRESS` uses `protocol`, `address`, and `command`.
 * `IR_CODE_RAW` uses `frequency_hz`, `duty_cycle`, and `data`.
 */
typedef struct {
    const char *name;
    bruce_ir_code_type_t type;
    const char *protocol;
    const char *value;
    uint8_t bits;
    const char *address;
    const char *command;
    uint32_t frequency_hz;
    float duty_cycle;
    const uint32_t *data;
    size_t data_count;
} bruce_ir_code_t;

/**
 * @brief Transmits raw timing data over RMT.
 *
 * `repeats` means additional complete transmissions after the initial
 * transmission, matching the Bruce IR file/menu convention.
 * Durations longer than one RMT symbol are emitted as consecutive symbols;
 * zero-duration transitions are collapsed.
 *
 * @param timings_us Raw mark/space durations in microseconds.
 * @param timing_count Number of entries in timings_us.
 * @param frequency_hz Carrier frequency in Hz, e.g. BRUCE_IR_DEFAULT_FREQUENCY_HZ,
 * or zero for an unmodulated waveform.
 * @param repeats Additional complete transmissions after the initial one.
 * @permission ir
 */
bruce_result_t
ir__transmit_raw(const uint32_t *timings_us, size_t timing_count, uint32_t frequency_hz, uint8_t repeats);

/** @brief Transmits an IR-library record described by a bruce_ir_code_t. */
bruce_result_t ir__transmit_code(const bruce_ir_code_t *code, uint8_t repeats);

/**
 * @brief Transmits hexadecimal scalar data using NEC, NECext, Samsung32, SIRC, SIRC15, or SIRC20.
 *
 * Protocol matching is case-insensitive.
 *
 * @param data_hex Scalar data to transmit, as hex text.
 * @param protocol Protocol name, e.g. "NEC" (case-insensitive).
 * @param bits Number of data bits to send.
 * @param repeats Additional complete transmissions after the initial one.
 * @permission ir
 */
bruce_result_t ir__transmit(const char *data_hex, const char *protocol, uint8_t bits, uint8_t repeats);

/**
 * @brief Transmits a parsed Bruce/Flipper address and command pair.
 *
 * Byte strings may be contiguous ("04000000") or space-separated
 * ("04 00 00 00").
 *
 * @param protocol Protocol name.
 * @param address_hex Address bytes, as hex text.
 * @param command_hex Command bytes, as hex text.
 * @param repeats Additional complete transmissions after the initial one.
 * @permission ir
 */
bruce_result_t
ir__transmit_parsed(const char *protocol, const char *address_hex, const char *command_hex, uint8_t repeats);

/**
 * @brief Receives one signal and writes a complete NUL-terminated version-1 IR file record.
 *
 * Concurrent calls and persistent listeners share the RMT receiver. Each
 * receives captures completed after it joins, in its own requested format.
 * Local transmissions pause reception without clearing pending captures.
 * Decoded mode recognizes NEC; unrecognized signals return
 * BRUCE_ERR_UNSUPPORTED so callers can retry with raw=true.
 *
 * @param raw If true, records raw timings instead of attempting to decode a known protocol.
 * @param timeout_ms Time to wait for a signal, in milliseconds.
 * @param out Buffer to receive the NUL-terminated .ir record.
 * @param out_size Size of out in bytes.
 * @permission ir
 */
bruce_result_t ir__receive(bool raw, uint32_t timeout_ms, char *out, size_t out_size);

/**
 * @brief Keeps the receiver listening for this process, until ir__listen_stop() or it exits.
 *
 * Repeated starts by this process are idempotent. Up to six subscriptions
 * (including pending ir__receive calls) share one channel. Each has an
 * independent cursor over the last three captures. Older unread data expires.
 * The last subscription to leave releases the channel.
 *
 * @permission ir
 */
bruce_result_t ir__listen_start(void);

/**
 * @brief Takes the next signal heard while listening, without waiting.
 *
 * Writes it as ir__receive() does: a parsed record when it decodes as NEC,
 * else raw timings. NEC's repeat frames (a held button) are skipped.
 *
 * @param out Buffer to receive the NUL-terminated .ir record.
 * @param out_size Size of out in bytes.
 * @return BRUCE_ERR_TIMEOUT when nothing was heard since the last call,
 *         BRUCE_ERR_INVALID_STATE when this process isn't listening.
 * @permission ir
 */
bruce_result_t ir__listen_take(char *out, size_t out_size);

/**
 * @brief Stops listening, started with ir__listen_start().
 *
 * @return BRUCE_ERR_INVALID_STATE when this process wasn't listening.
 * @permission ir
 */
bruce_result_t ir__listen_stop(void);

/**
 * @brief Whether a captured record is the same button as a file's record.
 *
 * Parsed records match when they send the same frame: a "value:" and a
 * Flipper "address:"/"command:" pair (NEC, NECext, Samsung32, SIRC) compare
 * alike. Raw ones match when their timings agree within a quarter. Either
 * text may be a whole .ir file: its first record is used.
 *
 * @param record A record, e.g. a remote button's lines.
 * @param heard Another, e.g. from ir__listen_take().
 */
bool ir__record_matches(const char *record, const char *heard);

/**
 * @brief Replays every valid parsed/raw record in a Bruce/Flipper version-1 .ir file.
 *
 * Supported parsed records are the same protocols accepted by
 * ir__transmit().
 *
 * @param path Path of the .ir file to replay.
 * @param repeats Additional complete transmissions of each record after its initial one.
 * @permission ir, storage
 */
bruce_result_t ir__transmit_file(const char *path, uint8_t repeats);

/**
 * @brief Replays one or more version-1 records already held in memory.
 *
 * This is useful for testing a learned capture before it is saved and
 * requires only `ir`.
 *
 * @param contents Version-1 .ir file records, as text already held in memory.
 * @param repeats Additional complete transmissions of each record after its initial one.
 * @permission ir
 */
bruce_result_t ir__transmit_record(const char *contents, uint8_t repeats);

/** @brief Returns the infrared transmitter pin, or -1 if the board has none. */
int ir__tx_pin(void);
/** @brief Returns the infrared receiver pin, or -1 if the board has none. */
int ir__rx_pin(void);
