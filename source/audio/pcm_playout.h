#pragma once

#include <stdint.h>

// CellAudio has 256 frames per block, with up to 16 DMA slots. Track media
// time separately from the port cursor, which runs even through silence.
struct PcmPlayout {
    struct Block {
        uint64_t end = 0;
        bool media = false;
    };
    Block slots[16]{};
    unsigned cursor = 0;
    bool initialized = false;
    uint64_t played = 0;

    void observe(unsigned current, unsigned count) {
        if (!initialized) {
            cursor = current;
            initialized = true;
        }
        while (cursor != current) {
            if (slots[cursor].media) played = slots[cursor].end;
            slots[cursor] = {};
            cursor = (cursor + 1) % count;
        }
    }

    void submit(unsigned slot, bool media, uint64_t end) {
        slots[slot] = {end, media};
    }

    static uint64_t frames_us(uint64_t frames) {
        return frames * 125 / 6;  // 48 kHz, round once from the origin
    }
};
