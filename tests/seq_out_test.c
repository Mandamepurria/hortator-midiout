/* SPDX-License-Identifier: GPL-3.0-only
 * Drum machine fork: 2026 DEADACTIVE */
/* SEQ OUT (seq.c sq_on / sq_block): the sequencer's hits go out as MIDI notes on the SYNC outputs, channel = track 1..8.
 * A drum: Note On at the hit, Note Off SQ_HOLD samples later. ACID: Note Off when the gate closes; a slid step is legato
 * (the new note on, then the old one off). SYNC OFF and a muted track send nothing. */
#include "drum_host.h"

static int fails;
static int check(const char *what, int ok)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        fails++;
    return ok;
}

/* what the block(s) put into the USB MIDI out ring, as (status << 16 | note << 8 | vel), in order */
#define EVMAX 4096
static uint32_t ev[EVMAX], nev;
static uint32_t ev_blk[EVMAX];
static uint32_t tblk;

static void drain(void)
{
    while (mo_r != mo_w) {
        uint32_t p = midi_out_q[mo_r % MQ];
        mo_r++;
        if (((p >> 8) & 0xF0u) >= 0x80u && ((p >> 8) & 0xF0u) <= 0x90u && nev < EVMAX) {
            ev[nev] = (p >> 8 & 0xFFu) << 16 | (p >> 16 & 0xFFu) << 8 | (p >> 24 & 0xFFu);
            ev_blk[nev++] = tblk;
        }
    }
}

static void run_blocks(uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        render_mix(0, 0, CTL);
        tblk++;
        drain();
    }
}

static uint32_t count(uint32_t status, uint32_t note)   /* events of status (note 0xFFFF: any) */
{
    uint32_t i, c = 0;
    for (i = 0; i < nev; i++)
        c += (ev[i] >> 16) == status && (note == 0xFFFFu || ((ev[i] >> 8) & 0xFFu) == note);
    return c;
}

static void setup(void)
{
    uint32_t i;
    host_init();
    usb.config = 1;
    mo_r = mo_w = 0;
    nev = 0;
    tblk = 0;
    song.g[G_SYNC] = SY_USB;
    song.g[G_BPM] = 120;
    song.g[G_CLOCK] = 0;
    for (i = 0; i < NTRK; i++)
        memset(trk[i].step, 0, sizeof trk[i].step);
}

int main(void)
{
    uint32_t i, on0, off0;
    track_t *d, *a;

    /* ---- a drum on track 3 (channel 3): steps 0, 4, 8, 12 of the 16 ---- */
    setup();
    d = &trk[2];
    d->p[P_MODEL] = DM_K808;
    d->p[P_SDIV] = 2;
    d->p[P_SLEN] = 16;
    for (i = 0; i < 16u; i += 4u)
        d->step[i].on = 1;
    d->step[8].nt = 5;
    d->step[12].acc = 1;
    transport_req = 1;
    run_blocks(2u * FS / CTL);                          /* 2 s at 120 BPM: one bar of 4 beats */
    on0 = count(0x92u, 0xFFFFu);
    off0 = count(0x82u, 0xFFFFu);
    check("drum: Note Ons on channel 3 (track 3): 4 in the bar (2 s at 120 BPM)", on0 == 4u);
    check("drum: a Note Off for each Note On (all but one in flight)", off0 + 1u >= on0 && off0 <= on0);
    check("drum: note 60 (C4) at NOTE 0, 65 at NOTE +5", count(0x92u, 60u) > 0 && count(0x92u, 65u) > 0);
    {
        uint32_t k, acc = 0, ok = 1, ok_len = 1;
        for (k = 0; k < nev; k++) {
            if ((ev[k] >> 16) == 0x92u) {
                uint32_t vel = ev[k] & 0xFFu;
                acc += vel == 127u;
                ok &= vel == 96u || vel == 127u;
            }
        }
        for (k = 0; k + 1u < nev; k++)
            if ((ev[k] >> 16) == 0x92u && (ev[k + 1] >> 16) == 0x82u)
                ok_len &= ev_blk[k + 1] - ev_blk[k] <= SQ_HOLD / CTL + 1u;
        check("drum: velocity 96, accent 127", ok && acc > 0);
        check("drum: the Note Off follows the On after ~20 ms (<= 28 blocks)", ok_len);
    }
    check("drum: nothing on the other channels", count(0x90u, 0xFFFFu) + count(0x91u, 0xFFFFu) + count(0x93u, 0xFFFFu) +
          count(0x94u, 0xFFFFu) + count(0x95u, 0xFFFFu) + count(0x96u, 0xFFFFu) + count(0x97u, 0xFFFFu) == 0u);
    transport_req = 2;
    run_blocks(CTL);
    run_blocks(SQ_HOLD / CTL + 2u);
    check("STOP: no note left on", count(0x92u, 0xFFFFu) == count(0x82u, 0xFFFFu));

    /* ---- SYNC OFF: nothing ---- */
    setup();
    song.g[G_SYNC] = 0;
    d = &trk[0];
    d->p[P_MODEL] = DM_K808;
    d->p[P_SDIV] = 2;
    d->step[0].on = d->step[4].on = 1;
    transport_req = 1;
    run_blocks(FS / CTL);
    check("SYNC OFF: no notes", nev == 0u);

    /* ---- a muted track: nothing ---- */
    setup();
    d = &trk[0];
    d->p[P_MODEL] = DM_K808;
    d->p[P_SDIV] = 2;
    d->p[P_MUTE] = 1;
    d->step[0].on = d->step[4].on = 1;
    transport_req = 1;
    run_blocks(FS / CTL);
    check("muted track: no notes", nev == 0u);

    /* ---- ACID on track 7 (channel 8): note 0 slides into note 7; then a rest ---- */
    setup();
    a = &trk[6];
    a->p[P_MODEL] = DM_ACID;
    a->p[P_SDIV] = 2;
    a->p[P_SLEN] = 16;
    a->step[0].on = 1;
    a->step[0].nt = 0;
    a->step[0].slide = 1;
    a->step[1].on = 1;
    a->step[1].nt = 7;
    a->step[4].on = 1;
    a->step[4].nt = -12;
    transport_req = 1;
    run_blocks(2u * FS / CTL);
    check("acid: Note Ons on channel 7 (track 7): 3 steps in the bar", count(0x96u, 0xFFFFu) == 3u);
    check("acid: notes 60, 67 and 48", count(0x96u, 60u) > 0 && count(0x96u, 67u) > 0 && count(0x96u, 48u) > 0);
    {
        uint32_t k, legato = 0;
        for (k = 0; k + 1u < nev; k++)       /* the slid-to note on, then the slid-from one off, in the same block */
            if (ev[k] >> 16 == 0x96u && ((ev[k] >> 8) & 0xFFu) == 67u && ev[k + 1] >> 16 == 0x86u &&
                ((ev[k + 1] >> 8) & 0xFFu) == 60u && ev_blk[k] == ev_blk[k + 1])
                legato++;
        check("acid: SLIDE is legato (Note On 67, then Note Off 60)", legato > 0u);
    }
    transport_req = 2;
    run_blocks(2u * CTL);
    check("acid: STOP: every note ended", count(0x96u, 0xFFFFu) == count(0x86u, 0xFFFFu));

    printf(fails ? "seq_out_test: %d FAILED\n" : "seq_out_test: all passed\n", fails);
    return fails != 0;
}
