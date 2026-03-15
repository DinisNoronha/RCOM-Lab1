// Link layer protocol implementation

#define _POSIX_C_SOURCE 199309L

#include "link_layer.h"
#include "serial_port.h"

#include <stdio.h>
#include <stdbool.h>
#include <signal.h>
#include <unistd.h>
#include <string.h>

#define _POSIX_SOURCE 1

STATE state = START;

int transmitAlarmCount = 0;
bool transmitShouldSend = true;
bool alarmEnabled = false;

LinkLayer linkLayer;

// Sequence numbers for data frames (global, shared between llwrite/llread)
static int txSequenceNumber = 0;  // Transmitter's sequence
static int rxSequenceNumber = 0;  // Receiver's expected sequence

////////////////////////////////////////////////
// LLOPEN
////////////////////////////////////////////////
int llopen(LinkLayer connectionParameters)
{
    if (openSerialPort(connectionParameters.serialPort, connectionParameters.baudRate) < 0)
    {
        perror("openSerialPort");
        return -1;
    }
    
    linkLayer = connectionParameters;
    state = START;
    
    // Reset sequence numbers
    txSequenceNumber = 0;
    rxSequenceNumber = 0;

    if (connectionParameters.role == LlRx)
    {
        unsigned char byte;
        
        while (state != STOP)
        {
            printf("Receiver: Waiting for SET...\n");
            int r = readByteSerialPort(&byte);
            if (r > 0) {
                stateUpdate(&state, byte, A_TX, C_SET);
                printf("Receiver: Got byte 0x%02X, state=%d\n", byte, state);
            }
        }

        unsigned char uaFrame[5] = {FLAG, A_RX, C_UA, A_RX ^ C_UA, FLAG};
        writeBytesSerialPort(uaFrame, 5);
        printf("Receiver: Sent UA frame.\n");

        return 1;
    }
    else if (connectionParameters.role == LlTx)
    {
        configureAlarm();
        int retries = 0;
        bool success = false;

        while (retries < connectionParameters.nRetransmissions && !success)
        {
            printf("Transmitter: Retry number %d\n", retries);
            unsigned char setFrame[5] = {FLAG, A_TX, C_SET, A_TX ^ C_SET, FLAG};
            writeBytesSerialPort(setFrame, 5);
            printf("Transmitter: Sent SET frame (try %d)\n", retries + 1);

            alarm(connectionParameters.timeout);
alarmEnabled = true;
transmitShouldSend = false;

printf("DEBUG: Set transmitShouldSend=false, alarmEnabled=true\n");

state = START;
unsigned char byte;

// Force a small delay to ensure we enter the loop before alarm
// (This is a hack for debugging)
usleep(100); // 100 microseconds

printf("DEBUG: About to check while condition: state=%d, transmitShouldSend=%d\n", 
       state, transmitShouldSend);

while (state != STOP && !transmitShouldSend)
{
    printf("DEBUG: Inside while loop iteration (transmitShouldSend=%d)\n", transmitShouldSend);
    
    int r = readByteSerialPort(&byte);
    
    printf("DEBUG: After read, r=%d, transmitShouldSend=%d\n", r, transmitShouldSend);
    
    // If read was interrupted by alarm, r might be -1
    // But transmitShouldSend will be true, so loop will exit
    
    if (r > 0) {
        stateUpdate(&state, byte, A_RX, C_UA);
        printf("Transmitter: received 0x%02X, state=%d\n", byte, state);
    } else if (r < 0) {
        // Error or interrupted - check if it's just the alarm
        printf("DEBUG: readByteSerialPort error, checking transmitShouldSend=%d\n", transmitShouldSend);
        // Loop will exit if transmitShouldSend is true
    }
}

printf("DEBUG: Exited while loop: state=%d, transmitShouldSend=%d\n", 
       state, transmitShouldSend);

            alarm(0);
            alarmEnabled = false;

            if (state == STOP) {
                success = true;
            } else {
                retries++;
                printf("Transmitter: Timeout! Retry %d/%d\n", retries, connectionParameters.nRetransmissions);
            }
        }

        if (!success)
        {
            printf("Transmitter: UA not received after %d tries, giving up.\n", connectionParameters.nRetransmissions);
            return -1;
        }

        printf("Transmitter: Connection established.\n");
        return 1;
    }

    return -1;
}

////////////////////////////////////////////////
// LLWRITE
////////////////////////////////////////////////
int llwrite(const unsigned char *buf, int bufSize)
{
    unsigned char frame[2 * bufSize + 6];
    int frameIndex = 0;
    unsigned char A = A_TX;
    unsigned char C = (txSequenceNumber == 0) ? 0x00 : 0x40;
    unsigned char BCC1 = A ^ C;

    // Build frame
    frame[frameIndex++] = FLAG;
    frame[frameIndex++] = A;
    frame[frameIndex++] = C;
    frame[frameIndex++] = BCC1;

    // Calculate BCC2 and stuff data
    unsigned char BCC2 = 0x00;
    for (int i = 0; i < bufSize; i++) {
        BCC2 ^= buf[i];
        if (buf[i] == FLAG || buf[i] == 0x7D) {
            frame[frameIndex++] = 0x7D;
            frame[frameIndex++] = buf[i] ^ 0x20;
        } else {
            frame[frameIndex++] = buf[i];
        }
    }

    // Stuff BCC2
    if (BCC2 == FLAG || BCC2 == 0x7D) {
        frame[frameIndex++] = 0x7D;
        frame[frameIndex++] = BCC2 ^ 0x20;
    } else {
        frame[frameIndex++] = BCC2;
    }

    frame[frameIndex++] = FLAG;

    // Expected responses
    unsigned char expectedRR = (txSequenceNumber == 0) ? 0x85 : 0x05;
    unsigned char expectedREJ = (txSequenceNumber == 0) ? 0x01 : 0x81;

    int retries = 0;
    bool ackReceived = false;

    while (retries < linkLayer.nRetransmissions && !ackReceived)
    {
        // Send frame
        writeBytesSerialPort(frame, frameIndex);
        printf("Transmitter: Sent I-frame (seq=%d, try=%d, size=%d bytes)\n", 
               txSequenceNumber, retries + 1, bufSize);

        // Start timeout
        alarm(linkLayer.timeout);
        alarmEnabled = true;
        transmitShouldSend = false;

        // Wait for RR or REJ
        STATE localState = START;
        unsigned char byte;
        unsigned char receivedC = 0;
        bool gotResponse = false;

        while (!gotResponse && !transmitShouldSend)
        {
            int r = readByteSerialPort(&byte);
            if (r > 0) {
                // Store control field when we receive it
                if (localState == A_RCV) {
                    receivedC = byte;  // This is the C field
                    
                }
                
                stateUpdate(&localState, byte, A_RX, expectedRR);
                
                if (localState == STOP) {
                    // Complete frame received
                    if (receivedC == expectedRR) {
                        printf("Transmitter: Received RR (ACK for seq %d)\n", txSequenceNumber);
                        ackReceived = true;
                    } else if (receivedC == expectedREJ) {
                        printf("Transmitter: Received REJ (NACK for seq %d), will retry\n", txSequenceNumber);
                        // ackReceived remains false
                    } else {
                        printf("Transmitter: Received unexpected control 0x%02X\n", receivedC);
                    }
                    gotResponse = true;
                }
            }
        }

        alarm(0);
        alarmEnabled = false;

        if (!ackReceived) {
            retries++;
            if (transmitShouldSend) {
                printf("Transmitter: Timeout! Retry %d/%d\n", retries, linkLayer.nRetransmissions);
            } else {
                printf("Transmitter: REJ received, retry %d/%d\n", retries, linkLayer.nRetransmissions);
            }
        }
    }

    if (!ackReceived) {
        printf("Transmitter: Failed to send frame after %d retries\n", linkLayer.nRetransmissions);
        return -1;
    }

    txSequenceNumber ^= 1;
    return bufSize;
}

////////////////////////////////////////////////
// LLREAD
////////////////////////////////////////////////
int llread(unsigned char *packet)
{
    unsigned char byte;
    unsigned char raw[2048];
    int rawIndex = 0;

    // Wait for opening FLAG
    while (1) {
        int r = readByteSerialPort(&byte);
        if (r < 0) {
            perror("readByteSerialPort");
            return -1;
        } else if (r == 0) {
            continue;
        }
        
        if (byte == FLAG) {
            raw[rawIndex++] = byte;
            printf("Receiver: Found opening FLAG\n");
            break;
        }
    }

    // Read until closing FLAG
    while (1) {
        int r = readByteSerialPort(&byte);
        if (r < 0) {
            perror("readByteSerialPort");
            return -1;
        } else if (r == 0) {
            continue;
        }
        
        raw[rawIndex++] = byte;
        
        if (byte == FLAG) {
            if (rawIndex == 2) {
                printf("Receiver: Double FLAG detected, restarting frame\n");
                rawIndex = 1;  // Keep the second FLAG as opening
                raw[0] = FLAG;
                continue;  // Keep reading the new frame
            }
            printf("Receiver: Found closing FLAG\n");
            break;
        }
        
        if (rawIndex >= (int)sizeof(raw) - 1) {
            fprintf(stderr, "llread: frame too long\n");
            return -1;
        }
    }

    // Frame validation
    if (rawIndex < 6) {
        fprintf(stderr, "llread: frame too short (%d bytes)\n", rawIndex);
        return -1;
    }

    // Extract header
    unsigned char A = raw[1];
    unsigned char C = raw[2];
    unsigned char BCC1 = raw[3];
    
    if ((A ^ C) != BCC1) {
        printf("Receiver: BCC1 error. A=0x%02X C=0x%02X BCC1=0x%02X\n", A, C, BCC1);
        
        // Send REJ
        unsigned char rejControl = (rxSequenceNumber == 0) ? 0x01 : 0x81;
        unsigned char rejFrame[5] = {FLAG, A_RX, rejControl, (unsigned char)(A_RX ^ rejControl), FLAG};
        writeBytesSerialPort(rejFrame, 5);
        printf("Receiver: Sent REJ due to BCC1 error\n");
        
        return -1;
    }

    // Destuff payload
    int dataRawStart = 4;
    int dataRawEnd = rawIndex - 2;
    unsigned char destuffed[2048];
    int dstIdx = 0;
    
    for (int i = dataRawStart; i <= dataRawEnd; i++) {
        unsigned char b = raw[i];
        if (b == 0x7D) {
            if (i + 1 > dataRawEnd) {
                fprintf(stderr, "llread: bad stuffing (escape at end)\n");
                return -1;
            }
            i++;
            destuffed[dstIdx++] = raw[i] ^ 0x20;
        } else {
            destuffed[dstIdx++] = b;
        }
    }

    if (dstIdx < 1) {
        fprintf(stderr, "llread: no BCC2 found\n");
        return -1;
    }

    // Validate BCC2
    unsigned char recvdBCC2 = destuffed[dstIdx - 1];
    int dataLen = dstIdx - 1;

    unsigned char calcBCC2 = 0x00;
    for (int i = 0; i < dataLen; i++) {
        calcBCC2 ^= destuffed[i];
    }

    if (calcBCC2 != recvdBCC2) {
        printf("Receiver: BCC2 error (calc=0x%02X recv=0x%02X)\n", calcBCC2, recvdBCC2);
        
        // Send REJ
        unsigned char rejControl = (rxSequenceNumber == 0) ? 0x01 : 0x81;
        unsigned char rejFrame[5] = {FLAG, A_RX, rejControl, (unsigned char)(A_RX ^ rejControl), FLAG};
        writeBytesSerialPort(rejFrame, 5);
        printf("Receiver: Sent REJ (seq %d) due to BCC2 error\n", rxSequenceNumber);
        
        return -1;
    }

    // Check sequence number
    unsigned char expectedC = (rxSequenceNumber == 0) ? 0x00 : 0x40;
    
    if (C != expectedC) {
        printf("Receiver: Duplicate frame (got seq %d, expected seq %d)\n", 
               (C == 0x00) ? 0 : 1, rxSequenceNumber);
        
        // Send RR for already-accepted frame (don't advance sequence)
        unsigned char rrControl = (rxSequenceNumber == 0) ? 0x05 : 0x85;
        unsigned char rrFrame[5] = {FLAG, A_RX, rrControl, (unsigned char)(A_RX ^ rrControl), FLAG};
        writeBytesSerialPort(rrFrame, 5);
        printf("Receiver: Sent duplicate RR\n");
        
        return 0; // No new data
    }

    // Frame is valid - copy data
    memcpy(packet, destuffed, dataLen);

    // Send RR acknowledging this frame
    rxSequenceNumber ^= 1; // Advance to next expected sequence
    unsigned char rrControl = (rxSequenceNumber == 0) ? 0x05 : 0x85;
    unsigned char rrFrame[5] = {FLAG, A_RX, rrControl, (unsigned char)(A_RX ^ rrControl), FLAG};
    writeBytesSerialPort(rrFrame, 5);
    printf("Receiver: Sent RR (next expected seq=%d)\n", rxSequenceNumber);

    return dataLen;
}

////////////////////////////////////////////////
// LLCLOSE
////////////////////////////////////////////////
int llclose()
{
    state = START;
    
    if (linkLayer.role == LlTx)
    {
        unsigned char discFrame[5] = {FLAG, A_TX, C_DISC, A_TX ^ C_DISC, FLAG};
        writeBytesSerialPort(discFrame, 5);
        printf("Transmitter: Sent DISC.\n");

        unsigned char byte;
        while (state != STOP)
        {
            int r = readByteSerialPort(&byte);
            if (r > 0)
                stateUpdate(&state, byte, A_RX, C_DISC);
        }

        unsigned char uaFrame[5] = {FLAG, A_TX, C_UA, A_TX ^ C_UA, FLAG};
        writeBytesSerialPort(uaFrame, 5);
        printf("Transmitter: Sent UA, connection closed.\n");

        closeSerialPort();
        return 0;
    }
    else if (linkLayer.role == LlRx)
    {
        unsigned char byte;
        while (state != STOP)
        {
            int r = readByteSerialPort(&byte);
            if (r > 0) {
                stateUpdate(&state, byte, A_TX, C_DISC);
            }
        }

        unsigned char discFrame[5] = {FLAG, A_RX, C_DISC, A_RX ^ C_DISC, FLAG};
        writeBytesSerialPort(discFrame, 5);
        printf("Receiver: Sent DISC.\n");

        state = START;
        while (state != STOP)
        {
            int r = readByteSerialPort(&byte);
            if (r > 0)
                stateUpdate(&state, byte, A_TX, C_UA);
        }

        printf("Receiver: Received UA, closing connection.\n");
        closeSerialPort();
        return 0;
    }

    return -1;
}

void stateUpdate(STATE *state, unsigned char byte, unsigned char A_expected, unsigned char C_expected)
{
    switch (*state) {
        case START:
            if (byte == FLAG)
                *state = FLAG_RCV;
            break;

        case FLAG_RCV:
            if (byte == A_expected)
                *state = A_RCV;
            else if (byte != FLAG)
                *state = START;
            break;

        case A_RCV:
            if (byte == C_expected)
                *state = C_RCV;
            else if (byte == FLAG)
                *state = FLAG_RCV;
            else
                *state = START;
            break;

        case C_RCV:
            if (byte == (A_expected ^ C_expected))
                *state = BCC_OK;
            else if (byte == FLAG)
                *state = FLAG_RCV;
            else
                *state = START;
            break;

        case BCC_OK:
            if (byte == FLAG)
                *state = STOP;
            else
                *state = START;
            break;

        case STOP:
            break;
    }
}

void alarmHandler(int signal)
{
    if (alarmEnabled) {
        transmitAlarmCount++;
        transmitShouldSend = true;
        printf("Alarm triggered! Count=%d\n", transmitAlarmCount);
    }
}

void configureAlarm(void)
{
    struct sigaction sa;
    sa.sa_handler = alarmHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // Don't restart interrupted system calls
    
    if (sigaction(SIGALRM, &sa, NULL) < 0) {
        perror("sigaction");
        exit(1);
    }
}