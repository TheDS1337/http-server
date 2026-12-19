#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>

int main(int argC, const char* args[])
{
    if( argC != 2 ) {
        printf("The server should be launched with a ip:port in mind.\n");
        return EXIT_FAILURE;
    };

    char socketAddress[INET_ADDRSTRLEN];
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

    int socketFd = socket(AF_INET, SOCK_STREAM, 0);

    if( socketFd == -1 ) {
        printf("Could not create a socket!: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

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

    if( listen(socketFd, 0) == -1 ) {
        printf("The socket could not listen: %s\n", strerror(errno));
        close(socketFd);
        return EXIT_FAILURE;
    }

    printf("Server is listening at %s:%u\n", ip, port);

    close(socketFd);

    return EXIT_SUCCESS;
}
