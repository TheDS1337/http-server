#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>

int color = 0x02;

int main(int argC, const char* args[])
{
    if( argC != 2 ) {
        printf("The server should be launched with a ip:port in mind.\n");
        return EXIT_FAILURE;
    };

    char socketAddress[64 /*INET_ADDRSTRLEN*/];
    strncpy(socketAddress, args[1], sizeof(socketAddress));
     
    // Extract the ip and port from the longer socket address
    char* colon = strchr(socketAddress, ':');

    if( !colon ) {
        printf("Incorrect host:port format");
        return EXIT_FAILURE;
    }

    *colon++ = '\0';

    const char* ip = socketAddress;
    const uint16_t port = (uint16_t) atoi(colon);
    
    // Convert the string ip into a in_addr object
    struct in_addr v4Address;

    if( strcmp(ip, "localhost") == 0 || strcmp(ip, "127.0.0.1") == 0 )
        v4Address.s_addr = htonl(INADDR_LOOPBACK);
    else if( inet_pton(AF_INET, ip, &v4Address) != 1 ) {
        printf("Could not convert the ip address %s into a binary format: %s\n", ip, strerror(errno));
        return EXIT_FAILURE;
    }

    int socketFd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK /* LINUX: possible to set to NON-BLOCKING here */, 0);

    if( socketFd == -1 ) {
        printf("Could not create a socket: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

    // Sockets are blocking by default, the main thread would sleep and wait for clients/data
    // Using fcntl, we can change them to NON-BLOCKING so that if no client connect/data received, 
    //  we'll get an errno instead
/*
    int flags = fcntl(socketFd, F_GETFL);

    if( flags == -1 ) {
        printf("Could not get socket flags: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

    flags |= O_NONBLOCK;

    fcntl(socketFd, F_SETFL, flags);
*/
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_addr = v4Address,

        // Ports are required to be in big-endian (left to right) byte order
        .sin_port = htons(port)
    };

    // Bind the created socket to an address identifier
    if( bind(socketFd, (struct sockaddr*) &address, sizeof(address)) == -1 ) {
        printf("Could not bind the socket to the address: %s\n", strerror(errno));
        
        close(socketFd);
        return EXIT_FAILURE;
    }

    // Start listening to any client
    if( listen(socketFd, SOMAXCONN) == -1 ) {
        printf("The socket could not listen: %s\n", strerror(errno));
        
        close(socketFd);
        return EXIT_FAILURE;
    }

    printf("Server is listening at %s:%u\n", ip, port);

    while( true ) {
        struct sockaddr_in clientAddress;
        socklen_t clientAddressLen = sizeof(clientAddress);

        int clientSocketFd = accept4(socketFd, (struct sockaddr*) &clientAddress, &clientAddressLen,
                SOCK_NONBLOCK /* Clients do not inherit NONBLOCK by default, so we use accept4 instead to set it */);

        if( clientSocketFd == -1 ) {
            if( errno == EAGAIN || errno == EWOULDBLOCK ) {
                usleep(10000);
                continue;
            }

            printf("Could not accept a connection from a client: %s\n", strerror(errno));
            continue; 
        }

        char clientIp[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &clientAddress.sin_addr, clientIp, sizeof(clientIp));

        const uint16_t clientPort = ntohs(clientAddress.sin_port);

        // Now that we've established a connection with a client, we're ready to receive data
        printf("Currently listening to the client %s:%u.\n", clientIp, clientPort);
       
        char req[1500], res[1500];
        ssize_t bytesReceived, bytesSent;
        size_t totalBytesReceived = 0, totalBytesSent = 0;
        ssize_t len;

        while( true ) {
            bytesReceived = recv(clientSocketFd, &req[totalBytesReceived], sizeof(req) - totalBytesReceived, 0);

            if( bytesReceived == -1 ) {
                if( errno == EAGAIN || errno == EWOULDBLOCK ) {
                    usleep(10000);
                    continue;
                }

                printf("Something weird happened with client %s:%u: %s\n", clientIp, clientPort, strerror(errno));
                break;
            } else if( bytesReceived == 0 ) {
                printf("Client %s:%u cut the connection.\n", clientIp, clientPort);
                break;
            }

            totalBytesReceived += (size_t) bytesReceived;

            if( req[totalBytesReceived - 1] != '\n' )
                continue;

            // When sent from console, '\n' is actually received, we replace it with '\0' and make a string out of it!
            req[--totalBytesReceived] = '\0';
            
            printf("\033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", color, clientIp, clientPort, color, req);

            if( strcmp(req, "stop") == 0 ) {
                len = snprintf(res, sizeof(res), "\033[31;1;4m%s:%u\033[0;31;1m:\033[0m Have a good night then!\n", ip, port);
                
                if( len++ > 0 ) {
                    while( (bytesSent = send(clientSocketFd, &res[totalBytesSent], (size_t) len - totalBytesSent, 0)) > 0 ) {
                        totalBytesSent += (size_t) bytesSent;

                        if( totalBytesSent == (size_t) len ) 
                            break;
                    }

                    totalBytesSent = 0;

                    if( bytesSent == -1 )
                        printf("Could not send message to client %s:%u, %s\n", clientIp, clientPort, strerror(errno));    
                }
                
                if( shutdown(clientSocketFd, SHUT_WR) == -1 ) {
                    printf("Could not shutdown connection with client %s:%u: %s\n", clientIp, clientPort, strerror(errno));
                    continue;
                }

                printf("The connection with %s:%u was cut short... ready for other clients\n", clientIp, clientPort);
            } else {
                // Since HTTP(S) servers are required to respond back, I'll keep this as a placeholder
                char msg[1024];
                if( !fgets(msg, sizeof(msg), stdin) )
                    continue;

                len = snprintf(res, sizeof(res), "\033[31;1;4m%s:%u\033[0;31;1m:\033[0m %s\n", ip, port, msg);

                if( len++ > 0 ) {                
                    while( (bytesSent = send(clientSocketFd, &res[totalBytesSent], (size_t) len - totalBytesSent, 0)) > 0 ) {
                        totalBytesSent += (size_t) bytesSent;

                        if( totalBytesSent == (size_t) len ) 
                            break;
                    }

                    totalBytesSent = 0;

                    if( bytesSent == -1 )
                        printf("Could not send message to client %s:%u: %s\n", clientIp, clientPort, strerror(errno));    
                }
            }

            totalBytesReceived = 0;
            memset(req, 0, sizeof(req));            
        }

        color++;

        close(clientSocketFd);
    }

    close(socketFd);

    return EXIT_SUCCESS;
}
