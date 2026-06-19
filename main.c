/*
Sumobob Project

Different modes:

SW2 -> Advanced stop-scan search
SW3 -> Simply spin/ram logic
SW4 -> Experimental logic (brainstormed by Sai, built with the help of claude): "snake" tracker -- forward + turn, flipping turn direction
                       each time the target leaves the beam. Rams straight once
                       close (TICKS_COMMIT) and re-aims with in-place pivots when
                       it loses the beam, so it drives THROUGH the opponent instead
                       of circling it off the ring. (beeps x3)
SW5 -> Center-strike logic
*/

#include    "xc.h"              
#include    "stdint.h"          
#include    "stdbool.h"         //

#include    "UBMP420.h"         // Include UBMP4.2 constants and functions
#include <builtins.h>

// Range variables (ultrasonic sensor)
#define TICKS_NEAR 350 //(~60cm)
#define TICKS_CONTACT 45    // point-blank -> full power (~8cm)
#define TICKS_COMMIT  130   // SW4: inside this -> straight full-power ram

// Searching steps & Acceleration Ramp (for traction control --lowk didn't do much in the end)
#define SEARCH_KICK_DUTY 9    // spin duty during a scan step (must break stiction)
#define SEARCH_KICK_PERIODS 10   // ~ms of spin per scan step
#define SETTLE_MS 15   // stop-and-settle before pinging
#define RAMP_MAX  2     // soft-start steps
static const uint8_t rampDuty[RAMP_MAX + 1] = {7, 9, 10};  // soft-start -> full

// SW5 EDGE-CENTER 
#define EDGE_KICK_DUTY 10   // edge-scan spin duty
#define EDGE_KICK_PERIODS 12   // ~ms per edge-scan / centring step
#define EDGE_MAX 10   // cap on opponent-width steps

// SW4 EXPERIMENTAL (snake) -- built with the help of CLaude
#define SNAKE_TURN_CUT 4    // inner-wheel duty cut on the far approach
#define REAIM_DUTY 9    // in-place re-aim pivot duty
#define REAIM_PERIODS 12    // ~ms per re-aim pivot step
#define LOST_LIMIT 5    // missed pings before giving up to a spin-search

// Helper function
void motorsStop(void)
{
    // Stop motors
    H8OUT = 0; H7OUT = 0;
    H6OUT = 0; H3OUT = 0;
}

// PWM helper function: PWM "periods" are ~1ms each, so 10 periods = ~10ms
void drive(uint8_t leftOn, uint8_t rightOn, bool leftFwd, bool rightFwd, uint8_t periods)
{
    for (uint8_t p = 0; p < periods; p++)
    {
        for (uint8_t q = 0; q < 10; q++)        // 10 q x 100us = ~1ms period
        {
            bool lOn = (q < leftOn);
            bool rOn = (q < rightOn);

            H8OUT = (lOn &&  leftFwd) ? 1 : 0;   // left forward
            H7OUT = (lOn && !leftFwd) ? 1 : 0;   // left reverse
            H3OUT = (rOn &&  rightFwd) ? 1 : 0;   // right forward
            H6OUT = (rOn && !rightFwd) ? 1 : 0;   // right reverse

            __delay_us(100);
        }
    }
}

// spin in place helper function
void spin(bool cw, uint8_t duty, uint8_t periods)
{
    drive(duty, duty, cw, !cw, periods);
}

// sw4 helper --built with claude
void curveForward(bool cw, uint8_t fwd)
{
    uint8_t inner = (fwd > SNAKE_TURN_CUT + 2) ? (uint8_t)(fwd - SNAKE_TURN_CUT) : 2;
    if (cw)
    {
        drive(fwd, inner, true, true, 60);   // forward-right (CW)
    }
    else
    {
        drive(inner, fwd, true, true, 60);   // forward-left  (CCW)
    }
}

// temporarily stopping motors helper
void settle(uint16_t ms)
{
    motorsStop();
    for (uint16_t i = 0; i < ms; i++)
    {
        __delay_ms(1);
    }
}

// ultrasonic code
uint16_t ping(void)
{
    uint16_t ticks = 0;
    uint16_t guard = 0;

    H5OUT = 0;
    __delay_us(5);
    H5OUT = 1;
    __delay_us(10);
    H5OUT = 0;

    while (H1IN == 0)
    {
        if (++guard >= 1200)
        {
            return 0;
        }
        __delay_us(2);
    }

    while (H1IN == 1)
    {
        __delay_us(10);
        ticks++;
    }
    return ticks;
}

// pizzo indicator helper
void beep(void)
{
    for (uint16_t i = 0; i < 200; i++)
    {
        BEEPER = 1;
        __delay_us(250);
        BEEPER = 0;
        __delay_us(250);
    }
}

// search and scan functionality
void searchScan(bool cw, uint8_t duty, uint8_t periods, uint16_t pauseMs)
{
    spin(cw, duty, periods);
    settle(pauseMs);
}

// advanced mdoe (SW2) search-scan logic and acceleration ramp logic
void runAdvanced(void)
{
    uint8_t ramp   = 0;
    bool locked = false;

    while (1)
    {
        uint16_t ticks = ping();

        if (ticks > 0 && ticks < TICKS_NEAR) // target in range
        {
            if (!locked) { 
                beep(); locked = true; 
            } // beep 
            if (ramp < RAMP_MAX) ramp++;
            drive(rampDuty[ramp], rampDuty[ramp], true, true, 60);   // soft-start acceleration (similar logic to the MechMania acceleration logic code)
        }
        else  // keep scanning
        {
            locked = false;
            ramp = 0;
            searchScan(true, SEARCH_KICK_DUTY, SEARCH_KICK_PERIODS, SETTLE_MS);
        }
    }
}

// simple mode (SW3) -- just spin and ram when in range (the only logic everyone else's bot pretty much did... we went above and beyond with the other modes ;) 
void runSimple(void)
{
    while (1)
    {
        uint16_t ticks = ping();

        if (ticks > 0 && ticks < TICKS_NEAR)
        {
            drive(10, 10, true, true, 60);     // ram head-on, full power
        }
        else
        {
            spin(true, 3, 5);  // keep spinning at 30%
        }
    }
}

//==============================================================================
// MODE: EXPERIMENTAL (SW4)  --  "snake" / bang-bang edge tracker  (kept as-is)
// Forward + turn, flipping the turn direction each time the target leaves the
// beam. Inside TICKS_COMMIT, ram dead straight. When the beam is lost, re-aim
// with an in-place pivot.
//==============================================================================
void runExperimental(void)
{
    bool    turnCW     = true; // clockwise
    bool    acquired   = false;
    bool    wasPresent = false;
    uint8_t lostRun    = 0;
    uint8_t ramp       = 0;

    while (1)
    {
        uint16_t ticks   = ping();
        bool     present = (ticks > 0 && ticks < TICKS_NEAR);

        if (present)
        {
            if (!acquired) { beep(); acquired = true; }
            lostRun = 0;
            LED1    = 0;                               // solid = tracking
            if (ramp < RAMP_MAX) ramp++;

            if (ticks < TICKS_COMMIT)
            {
                drive(10, 10, true, true, 60);         // close: ram dead straight
            }
            else
            {
                curveForward(turnCW, rampDuty[ramp]);  // far: snake toward target
            }
        }
        else if (acquired)
        {
            if (wasPresent) turnCW = !turnCW;          // flip on the edge
            lostRun++;

            if (lostRun <= LOST_LIMIT)
            {
                LED1 = 0;
                spin(turnCW, REAIM_DUTY, REAIM_PERIODS);   // in-place re-aim pivot
                settle(SETTLE_MS);
            }
            else
            {
                acquired = false;                      // really gone -> full search
                ramp     = 0;
                beep();
            }
        }
        else
        {
            LED1 = 1;
            searchScan(true, SEARCH_KICK_DUTY, SEARCH_KICK_PERIODS, SETTLE_MS);
        }

        wasPresent = present;
    }
}

// SW5 helper function to center on opponent and strike from the center
void centerOnOpponent(bool scanDirection)
{
    uint8_t seen = 1;  // already seen at this (leading) edge
    while (seen < EDGE_MAX)
    {
        spin(scanDirection, EDGE_KICK_DUTY, EDGE_KICK_PERIODS);  // scan across opponent
        settle(SETTLE_MS);
        uint16_t t = ping();
        if (t > 0 && t < TICKS_NEAR)
        {
            seen++;
        }
        else
        {
            break;  // other edge found 
        }
    }

    uint8_t back = (uint8_t)((seen + 1) / 2);   // reverse to the middle of the span
    for (uint8_t i = 0; i < back; i++)
    {
        spin(!scanDirection, EDGE_KICK_DUTY, EDGE_KICK_PERIODS);  // turn back to centre
        settle(SETTLE_MS);
    }
} 

// SW5 MODE: EDGE-CENTER STRIKE
void runEdgeCenter(void)
{
    uint8_t ramp = 0;
    bool locked = false;
    uint8_t blink = 0;

    while (1)
    {
        uint16_t ticks   = ping();
        bool present = (ticks > 0 && ticks < TICKS_NEAR);

        if (present) 
        {
            if (!locked) // currently seeing the opponent for the first time, so lock and center on them before ramming
            {
                beep();
                centerOnOpponent(true); 
                locked = true;
                ramp = 0;
            }

            // if we're already center-locked, just keep ramming and accelerating as long as we see them
            if (ramp < RAMP_MAX) ramp++;
            uint8_t duty = (ticks < TICKS_CONTACT) ? 10 : rampDuty[ramp]; // if within direct range full power, otherwise acceleration ramp fo traction
            drive(duty, duty, true, true, 60);
        }
        else // search and re-center if lost
        {
            if (locked) beep();
            locked = false;
            ramp = 0;
            blink ^= 1;
            LED1 = blink ? 0 : 1; 
            searchScan(true, SEARCH_KICK_DUTY, SEARCH_KICK_PERIODS, SETTLE_MS);
        }
    }
}

// main loop
int main(void)
{
    OSC_config(); // configure oscillator for 48MHz operation
    UBMP4_config();  // initialize hardware

    motorsStop(); // stop motors
    beep(); // pizzo indicator

    while (1)
    {
        LED1 = 1; // waiting for selection
        uint8_t mode = 0;
        if (SW2 == 0) mode = 1;
        else if (SW3 == 0) mode = 2;
        else if (SW4 == 0) mode = 3;
        else if (SW5 == 0) mode = 4;

        if (mode) // if it's been selected
        {
            while (SW2 == 0 || SW3 == 0 || SW4 == 0 || SW5 == 0) { } // wait release like debounce
            LED1 = 0; 

            if (mode == 1) runAdvanced();
            else if (mode == 2) runSimple();
            else if (mode == 3) runExperimental();
            else if (mode == 4) runEdgeCenter();
        }
    }
}