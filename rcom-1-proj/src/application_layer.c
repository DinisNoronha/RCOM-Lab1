// Application layer protocol implementation

#include "application_layer.h"
#include "link_layer.h"
#include <string.h>

#include <stdio.h>

int buildControlPacket(unsigned char *packet, unsigned char control, const char *filename, long fileSize) {
    int index = 0;
    packet[index++] = control; // C field

    // T1 = file size
    packet[index++] = 0x00;
    packet[index++] = sizeof(fileSize);
    for (int i = 0; i < sizeof(fileSize); i++)
        packet[index++] = (fileSize >> (8 * i)) & 0xFF;

    // T2 = filename
    packet[index++] = 0x01;
    int nameLen = strlen(filename);
    packet[index++] = nameLen;
    memcpy(&packet[index], filename, nameLen);
    index += nameLen;

    return index;
}

int buildDataPacket(unsigned char *packet, unsigned char seq, unsigned char *data, int size) {
    int index = 0;
    packet[index++] = 0x00;     // C = data packet
    packet[index++] = seq;      // N
    packet[index++] = size / 256; // L2
    packet[index++] = size % 256; // L1
    memcpy(&packet[index], data, size);
    index += size;
    return index;
}

long parseControlPacket(unsigned char *packet, char *filename) {
    int index = 1; // skip control byte
    long fileSize = 0;

    while (index < 256) {
        unsigned char T = packet[index++];
        unsigned char L = packet[index++];
        if (T == 0x00) { // file size
            for (int i = 0; i < L; i++)
                fileSize |= ((long)packet[index + i]) << (8 * i);
            index += L;
        } else if (T == 0x01) { // file name
            memcpy(filename, &packet[index], L);
            filename[L] = '\0';
            index += L;
        } else break;
    }
    return fileSize;
}

void applicationLayer(const char *serialPort, const char *role, int baudRate,
                      int nTries, int timeout, const char *filename)
{
    LinkLayerRole LinkLayerRole = strcmp("rx", role) ? LlTx : LlRx;
    LinkLayer params;

    // Copy serial port string (ex: "/dev/ttyS0")
    strcpy(params.serialPort, serialPort);

    // Assign the rest
    params.role = LinkLayerRole;
    params.baudRate = baudRate;
    params.nRetransmissions = nTries;
    params.timeout = timeout;

    // 0️⃣ Abrir ligação (handshake)
    if (llopen(params) < 0) {
        fprintf(stderr, "applicationLayer: llopen failed\n");
        return;
    }

    if (LinkLayerRole == LlTx) {
        // Transmitter
        FILE *f = fopen(filename, "rb");
        if (!f) {
            perror("fopen");
            llclose();
            return;
        }

        fseek(f, 0, SEEK_END);
        long fileSize = ftell(f);
        rewind(f);

        // START control packet
        unsigned char startPacket[512];
        int startSize = buildControlPacket(startPacket, 0x01, filename, fileSize);
        if (llwrite(startPacket, startSize) < 0) {  // ← CHECK RETURN VALUE!
        fprintf(stderr, "Error: Failed to send START packet\n");
        fclose(f);
        llclose();
        return;
    }

        // Data packets
        unsigned char buffer[256];
        int bytesRead;
        unsigned char seq = 0;
        while ((bytesRead = fread(buffer, 1, sizeof(buffer), f)) > 0) {
            unsigned char dataPacket[260];
            int packetSize = buildDataPacket(dataPacket, seq, buffer, bytesRead);
            
            if (llwrite(dataPacket, packetSize) < 0) {  // ← CHECK RETURN VALUE!
            fprintf(stderr, "Error: Failed to send data packet (seq=%d)\n", seq);
            fclose(f);
            llclose();
            return;
        }

            seq = (seq + 1) % 256;
        }
        fclose(f);

        // END control packet
        unsigned char endPacket[512];
        int endSize = buildControlPacket(endPacket, 0x02, filename, fileSize);
        if (llwrite(endPacket, endSize) < 0) {  // ← CHECK RETURN VALUE!
        fprintf(stderr, "Error: Failed to send END packet\n");
        llclose();
        return;
    }
    
    printf("File transfer completed successfully!\n");
    }
    else if (LinkLayerRole == LlRx) { // LlRx
        // Receiver: esperar START control packet
        unsigned char packet[2048];
        int ret = llread(packet); // podes verificar ret se quiseres
        if (ret < 0) {
        fprintf(stderr, "Error: Failed to receive START packet\n");
        llclose();
        return;
    }

        char receivedName[256];
        long fileSize = parseControlPacket(packet, receivedName);
        printf("Receiving file: %s (%ld bytes)\n", receivedName, fileSize);
        
        FILE *f = fopen(filename, "wb");
        if (!f) {
            perror("fopen");
            llclose();
            return;
        }

        // Ler dados até receber END
        while (1) {
            int r = llread(packet);
        if (r < 0) {
            fprintf(stderr, "applicationLayer: llread error\n");
            continue;
        }
        
        if (r == 0) {
            // Duplicate frame, ignore and continue
            printf("Application: Received duplicate frame, ignoring\n");
            continue;  // ← IMPORTANT: Don't process duplicates!
        }

        if (packet[0] == 0x02) { // END
            printf("Application: Received END packet\n");
            break;
        } else if (packet[0] == 0x00) { // DATA
            int dataSize = (packet[2] * 256) + packet[3];
            fwrite(&packet[4], 1, dataSize, f);
            printf("Application: Wrote %d bytes to file\n", dataSize);
        } else {
            // pacote desconhecido: ignora
            printf("Application: Unknown packet type 0x%02X\n", packet[0]);
        }
        }

        fclose(f);
        printf("File reception completed!\n");
    }

    // Fechar ligação no fim (uma vez)
    if (llclose() < 0) {
        fprintf(stderr, "applicationLayer: llclose failed\n");
    }

    //llopen(params);
    //llclose();
}