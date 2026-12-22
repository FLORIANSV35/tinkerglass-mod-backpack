#pragma once
#include <stdint.h>

/* How frames reach the radio's backpack. Every ExpressLRS backpack sends to the UID, and the radio's own
 * answers come that way, but what a TX backpack takes from the goggles depends on its chip: some take only
 * frames to the UID, some only frames to everyone. The radio answers an ask for its cached state
 * (MSP_ELRS_REQU_VTX_PKT) as soon as it holds one, which it does once its HT switch has been sent: an answer
 * within the wait says the way of that ask works. Asks alternate between the two ways, a few at first and again
 * when the HT switch goes on, until one is answered; then, every recheck, one ask to the UID moves back to the
 * standard way when it works.
 *
 * Against ExpressLRS Backpack 1.5.9 (437a4f4): the ask is the one its receivers send (RequestVTXPacket in
 * Vrx_main.cpp), and the answer, the radio's last VTx and HT packets, is what its TX backpack gives to it
 * (SendCachedMSP in Tx_main.cpp). Going on asking every refresh_ms once answered is not: a receiver asks once a
 * second in its first five seconds, until it hears anything. It is done because the TX sends a change of the HT
 * switch once, without a repeat, so a lost frame would leave head tracking on, or off, until the next change. */
typedef struct {
    int broadcast;      /* the way SET_PTR goes */
    int confirmed;      /* the radio answered an ask sent that way */
    int probing;        /* an ask is out, sent to everyone if probe_bc */
    int probe_bc;
    int probes;         /* unanswered asks in a row */
    int misses;         /* unanswered asks the confirmed way, in a row */
    long long next;     /* the next ask */
    long long until;    /* the end of the wait for the one out */
    long long recheck;  /* the next ask to the UID while frames go to everyone */
} addr_t;

/* Starts unconfirmed in the remembered way (broadcast: 1, to the UID: 0), an ask due now */
void addr_start(addr_t *a, int broadcast, long long now);

/* 1 when an ask is due now: send it to everyone if *bc. Also ends a wait nobody answered */
int addr_probe(addr_t *a, long long now, int *bc);

/* A message from the radio (not OSD text): 1 when the confirmed way changed */
int addr_heard(addr_t *a, long long now);

/* The radio's HT switch went on, so it holds a state to answer with: ask now if not confirmed */
void addr_kick(addr_t *a, long long now);
/* An ask is out and its answer may come now: what arrives may be the radio's cached state, not news */
int addr_answering(const addr_t *a, long long now);

/* The way remembered for this UID: 1 broadcast, 0 to the UID, -1 none */
int addr_load(const char *path, const uint8_t uid[6]);

/* Remembers the way for this UID (the last radio only); 0 on success */
int addr_save(const char *path, const uint8_t uid[6], int broadcast);
