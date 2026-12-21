#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/epoll.h>


#define MAX_CLIENTS 5
#define MAX_EVENTS MAX_CLIENTS + 1

struct ServerData {
    int socketFd;
};

struct ClientData {
    int socketFd;
    char ip[INET_ADDRSTRLEN];
    uint16_t port;
    char req[1500];
    char res[1500];
    ssize_t bytesReceived;
    ssize_t bytesSent;
    size_t totalBytesReceived;
    size_t totalBytesSent;
    ssize_t sentLen;
    int color;
};


int COLOR = 0x02;

int main(int argC, const char* args[])
{
    if( argC != 2 ) {
        printf("The server should be launched with a ip:port in mind.\n");
        return EXIT_FAILURE;
    };

    char socketAddress[INET_ADDRSTRLEN /* IP + \0 */ + 1 /* COLON */ + 5 /* PORT */];
    snprintf(socketAddress, sizeof(socketAddress), "%s", args[1]);
     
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

    // Now that we are ready to accept connections, let's create an event poll instance, and
    //  register our first event
    int eventPollFd = epoll_create1(0);

    if( eventPollFd == - 1 ) {
        printf("Could not create an event poll: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

    struct ServerData serverData = { .socketFd = socketFd };

    struct epoll_event event = {
        .events = EPOLLIN,
        .data = { .ptr = &serverData }
    };

    if( epoll_ctl(eventPollFd, EPOLL_CTL_ADD, socketFd, &event) == -1 ) {
        printf("Could not register an event for the server: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

    struct epoll_event events[MAX_EVENTS];
    int eventsCount;
    

    // Waiting for any occuring events
    while( true ) {
        eventsCount = epoll_wait(eventPollFd, events, MAX_EVENTS, -1);
        
        if( eventsCount == -1 ) {
            if( errno == EINTR )
                continue;

            printf("epoll_wait failure: %s\n", strerror(errno));
            break;
        }

        if( eventsCount == 0 )
            continue;

        for( int e = 0; e < eventsCount; e++ ) {
            const int fd = ((struct ServerData*) events[e].data.ptr)->socketFd;

            // Client connection/disconnection
            if( fd == socketFd ) {
                struct sockaddr_in clientAddress;
                socklen_t clientAddressLen = sizeof(clientAddress);
                
                int clientSocketFd = accept4(socketFd, (struct sockaddr*) &clientAddress, &clientAddressLen,
                        SOCK_NONBLOCK /* Clients do not inherit NONBLOCK by default, so we use accept4 instead to set it */);

                if( clientSocketFd == -1 ) {
                    if( errno != EAGAIN && errno != EWOULDBLOCK )
                        printf("Could not accept a connection from a client: %s\n", strerror(errno));

                    continue; 
                }

                struct ClientData* clientData = malloc(sizeof(struct ClientData));

                if( !clientData ) {
                    printf("Cannot allocate memory for client data: %s\n", strerror(errno));
                    
                    close(clientSocketFd);
                    continue;
                }

                clientData->socketFd = clientSocketFd;
                inet_ntop(AF_INET, &clientAddress.sin_addr, clientData->ip, sizeof(clientData->ip));
                clientData->port = ntohs(clientAddress.sin_port);
                clientData->totalBytesReceived = 0;
                clientData->totalBytesSent = 0;
                clientData->color = COLOR;

                event = (struct epoll_event) {
                    .events = EPOLLIN,
                    .data = { .ptr = clientData }
                };

                if( epoll_ctl(eventPollFd, EPOLL_CTL_ADD, clientSocketFd, &event) == -1 ) {
                    printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));
                    close(clientSocketFd);
                    free(clientData);

                    continue;
                }

                // Now that we've established a connection with a client, we're ready to receive data
                printf("Connected with the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m.\033[0m\n", clientData->color, clientData->ip, clientData->port, clientData->color);
                
                COLOR++;
            } else {
                // Exchange of data with one of the clients
                const uint32_t firedEvent = events[e].events;
                struct ClientData* clientData = (struct ClientData*) events[e].data.ptr;

                if( firedEvent & EPOLLERR ) {
                    if( epoll_ctl(eventPollFd, EPOLL_CTL_DEL, clientData->socketFd, nullptr) == - 1 )
                            printf("Could not unregister an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));

                    close(clientData->socketFd);
                    free(clientData);
                   
                    continue;
                }

                if( firedEvent & EPOLLIN ) {
                    while( true ) {
                        clientData->bytesReceived = recv(clientData->socketFd, &clientData->req[clientData->totalBytesReceived], sizeof(clientData->req) - clientData->totalBytesReceived, 0);

                        if( clientData->bytesReceived == -1 ) {
                            if( errno == EAGAIN || errno == EWOULDBLOCK ) 
                                break;

                            printf("Could not read a message from the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));
                            
                            if( epoll_ctl(eventPollFd, EPOLL_CTL_DEL, clientData->socketFd, nullptr) == - 1 )
                                    printf("Could not unregister an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));

                            close(clientData->socketFd);
                            free(clientData); clientData = nullptr;                           
                            
                            break;
                        } else if( clientData->bytesReceived == 0 ) {
                            printf("Client %s:%u cut the connection.\n", clientData->ip, clientData->port);
                            
                            if( epoll_ctl(eventPollFd, EPOLL_CTL_DEL, clientData->socketFd, nullptr) == - 1 )
                                    printf("Could not unregister an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));
                    
                            close(clientData->socketFd);
                            free(clientData); clientData = nullptr;
                   
                            break;
                        }

                        clientData->totalBytesReceived += (size_t) clientData->bytesReceived;

                        if( clientData->req[clientData->totalBytesReceived - 1] != '\n' )
                            continue;

                        // When sent from console, '\n' is actually received, we replace it with '\0' and make a string out of it!
                        clientData->req[--clientData->totalBytesReceived] = '\0';
                       
                        printf("\033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, clientData->req);
                        
                        clientData->totalBytesReceived = 0;
                        memset(clientData->req, 0, sizeof(clientData->req));

                        char msg[1024];
                        if( !fgets(msg, sizeof(msg), stdin) )
                            break;

                        clientData->sentLen = snprintf(clientData->res, sizeof(clientData->res), "\033[31;1;4m%s:%u\033[0;31;1m:\033[0m %s\n", ip, port, msg);
                        
                        if( clientData->sentLen++ > 0 ) {            
                            // Data read, now notify epoll about a possible sending event
                            event = (struct epoll_event) {
                                .events = EPOLLIN | EPOLLOUT,
                                .data = { .ptr = clientData }
                            };

                            if( epoll_ctl(eventPollFd, EPOLL_CTL_MOD, clientData->socketFd, &event) == - 1 )
                                printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));
                    
                        }

                        break;
                    }
                } else if( firedEvent & EPOLLHUP ) {
                    if( epoll_ctl(eventPollFd, EPOLL_CTL_DEL, clientData->socketFd, nullptr) == - 1 )
                            printf("Could not unregister an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));

                    close(clientData->socketFd);
                    free(clientData);
                   
                    continue;
                }

                if( clientData && firedEvent & EPOLLOUT ) {
                    // Since HTTP(S) servers are required to respond back, I'll keep this as a placeholder
                    while( true ) {
                        clientData->bytesSent = send(clientData->socketFd, &clientData->res[clientData->totalBytesSent], (size_t) clientData->sentLen - clientData->totalBytesSent, 0);

                        if( clientData->bytesSent == -1 ) {
                            if( errno == EAGAIN || errno == EWOULDBLOCK ) 
                                break;
                            
                            printf("Could not send a message to the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));    
                            
                            if( epoll_ctl(eventPollFd, EPOLL_CTL_DEL, clientData->socketFd, nullptr) == - 1 )
                                    printf("Could not unregister an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));

                            close(clientData->socketFd);
                            free(clientData);
                            
                            break;
                        }

                        clientData->totalBytesSent += (size_t) clientData->bytesSent;

                        if( clientData->totalBytesSent < (size_t) clientData->sentLen ) 
                            continue;

                        // Data sent, now notify epoll about a possible receiving event
                        event = (struct epoll_event) {
                            .events = EPOLLIN,
                            .data = { .ptr = clientData }
                        };

                        if( epoll_ctl(eventPollFd, EPOLL_CTL_MOD, clientData->socketFd, &event) == - 1 )
                            printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, strerror(errno));
                        
                        clientData->totalBytesSent = 0;
                        break;
                    }
                }
            }
        }
    }       
/*
        while( true ) {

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
            }

        }


    }
*/
    close(eventPollFd);
    close(socketFd);

    return EXIT_SUCCESS;
}
