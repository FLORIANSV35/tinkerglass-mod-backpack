#pragma once
#include <stdint.h>

/* How frames reach the radio's backpack. Every ExpressLRS backpack sends to the UID, and the radio's own
 * answers come that way, but what a TX backpack takes from the goggles depends on its chip: some take only
 * frames to the UID, some only frames to everyone. The radio answers an ask for its cached state
 * (MSP_ELRS_REQU_VTX_PKT) as soon as it holds one, which it does once its HT switch has been sent: an answer
 * within the wait says the way of that ask works.
 *
 * Against ExpressLRS Backpack 1.5.9 (437a4f4): the ask is the one its receivers send (RequestVTXPacket in
 * Vrx_main.cpp), once a second from their start until they hear the radio, for five seconds. The answer, the radio's
 * last VTx and HT packets, is what its TX backpack gives to it (SendCachedMSP in Tx_main.cpp). Here too the asks stop
 * at the first answer and are not repeated: a receiver that hears the radio does not ask on, and the answers go to
 * every receiver on the UID. What differs: some asks go to everyone, so there are more of them, and they start again
 * when the radio's HT switch goes on, the moment from which the way matters, to notice one that stopped working.
 * The UID is asked first each time, so frames go back to the standard way as soon as it works. And a radio never heard is
 * asked on, slowly: it may be switched on long after the mod, and its one "HT on" get lost. */
typedef struct {
    int broadcast;      /* the way SET_PTR goes: the last one that was answered, or remembered */
    int confirmed;      /* it was answered */
    int probing;        /* an ask is out, sent to everyone if probe_bc */
    int probe_bc;
    int probes;         /* the asks since the start or the kick */
    int heard;          /* the radio was, since the start */
    long long next;     /* the next ask, LLONG_MAX none */
    long long until;    /* the end of the wait for the one out */
} addr_t;

/* Starts in the remembered way (broadcast: 1, to the UID: 0), an ask due now */
void addr_start(addr_t *a, int broadcast, long long now);

/* 1 when an ask is due now: send it to everyone if *bc. Also ends a wait nobody answered */
int addr_probe(addr_t *a, long long now, int *bc);

/* A message from the radio (not OSD text): 1 when the way was not known to work, or is another one now */
int addr_heard(addr_t *a, long long now);

/* The way matters from now (the radio's HT switch went on, or the setting did): ask anew. Frames go on the way they
 * went until an ask is answered */
void addr_kick(addr_t *a, long long now);

/* The way remembered for this UID: 1 broadcast, 0 to the UID, -1 none */
int addr_load(const char *path, const uint8_t uid[6]);

/* Remembers the way for this UID (the last radio only); 0 on success */
int addr_save(const char *path, const uint8_t uid[6], int broadcast);
