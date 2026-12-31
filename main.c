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

#define FREE_N_NULL(x) { free(x); x = nullptr; }

#define MAX_EVENTS 10
#define REQ_BUFFER_SIZE 1500
#define RES_BUFFER_SIZE 1500

#define HTTP_HEADER_TO_BODY_SEP_STR "\r\n\r\n"
#define HTTP_HEADER_TO_BODY_SEP_LEN 4

#define HTTP_HEADER_CNTLEN_STR "content-length: "
#define HTTP_HEADER_CNTLEN_LEN 16

struct ServerData {
    int socketFd;
};

struct ClientData {
    int socketFd;
    char ip[INET_ADDRSTRLEN];
    uint16_t port;
    char req[REQ_BUFFER_SIZE];
    char res[RES_BUFFER_SIZE];
    ssize_t bytesReceived;
    ssize_t bytesSent;
    size_t totalBytesReceived;
    size_t totalBytesSent;
    ssize_t reqBodyLength;
    ssize_t sentLen;
    int color;
};

struct ServerData CreateServer(const char* ip, uint16_t port);
void AcceptClients(const int serverSocketFd, const int eventPollFd, struct epoll_event* event);
void ReadBytesFromClient(const int eventPollFd, struct ClientData** clientDataPtr);
void WriteBytesToClient(const int eventPollFd, struct ClientData** clientDataPtr, struct epoll_event* event);
void ClientCleanup(int eventPollFd, struct ClientData** dataPtr);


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
   
    const struct ServerData serverData = CreateServer(ip, port); 
    const int socketFd = serverData.socketFd;

    // Now that we are ready to accept connections, let's create an event poll instance, and
    //  register our first event
    const int eventPollFd = epoll_create1(0);

    if( eventPollFd == - 1 ) {
        printf("Could not create an event poll: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }


    struct epoll_event event = {
        .events = EPOLLIN,
        .data = { .ptr = (void *) &serverData }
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
            const void* socketData = events[e].data.ptr;

            // Client connection/disconnection
            if( socketData == &serverData )
                AcceptClients(socketFd, eventPollFd, &event);
            else {
                // Exchange of data with one of the clients
                const uint32_t firedEvent = events[e].events;
                struct ClientData* clientData = (struct ClientData*) socketData;

                if( firedEvent & EPOLLIN )
                {
                    ReadBytesFromClient(eventPollFd, &clientData);
 
                    if( !clientData )
                        continue;

                    const char* body = "Hello world";
                    if( (clientData->sentLen = snprintf(clientData->res, sizeof(clientData->res),
                                    "HTTP/1.1 200 OK\r\n"
                                    "Content-Type: text/html\r\n"
                                    "Content-Length: %zu\r\n"
                                    "\r\n%s", strlen(body), body))
                            >= (ssize_t) sizeof(clientData->res) )
                        clientData->sentLen = sizeof(clientData->res) - 1;                      

                    // Data read, now notify epoll about a possible sending event
                    event = (struct epoll_event) {
                        .events = EPOLLIN | EPOLLOUT,
                        .data = { .ptr = clientData }
                    };

                    if( epoll_ctl(eventPollFd, EPOLL_CTL_MOD, clientData->socketFd, &event) == - 1 )
                        printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip,
                                clientData->port, clientData->color, strerror(errno));
                }

                if( firedEvent & EPOLLOUT ) {
                    WriteBytesToClient(eventPollFd, &clientData, &event);
                    
                    if( !clientData )
                        continue;

                    if( epoll_ctl(eventPollFd, EPOLL_CTL_MOD, clientData->socketFd, &event) == - 1 )
                        printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip,
                                clientData->port, clientData->color, strerror(errno));
                }

                if( firedEvent & (EPOLLHUP|EPOLLERR) ) 
                    ClientCleanup(eventPollFd, &clientData);                                
            }
        }
    }       

    close(eventPollFd);
    close(socketFd);

    return EXIT_SUCCESS;
}

struct ServerData CreateServer(const char* ip, uint16_t port)
{
    // Convert the string ip into a in_addr object
    struct in_addr v4Address;

    if( strcmp(ip, "localhost") == 0 || strcmp(ip, "127.0.0.1") == 0 )
        v4Address.s_addr = htonl(INADDR_LOOPBACK);
    else if( inet_pton(AF_INET, ip, &v4Address) != 1 ) {
        printf("Could not convert the ip address %s into a binary format: %s\n", ip, strerror(errno));
        exit(EXIT_FAILURE);
    }

    const int socketFd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);

    if( socketFd == -1 ) {
        printf("Could not create a socket: %s\n", strerror(errno));
        exit(EXIT_FAILURE);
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
        exit(EXIT_FAILURE);
    }

    // Start listening to any client
    if( listen(socketFd, SOMAXCONN) == -1 ) {
        printf("The socket could not listen: %s\n", strerror(errno));
        
        close(socketFd);
        exit(EXIT_FAILURE);
    }

    printf("Server is listening at %s:%u\n", ip, port);

    return (struct ServerData) { .socketFd = socketFd };
}

void AcceptClients(const int serverSocketFd, const int eventPollFd, struct epoll_event* event)
{
    struct sockaddr_in clientAddress;
    socklen_t clientAddressLen;
    
    int clientSocketFd;

    while( true ) {
        clientAddressLen = sizeof(clientAddress);
        clientSocketFd = accept4(serverSocketFd, (struct sockaddr*) &clientAddress, &clientAddressLen,
            SOCK_NONBLOCK /* Clients do not inherit NONBLOCK by default, so we use accept4 instead to set it */);

        if( clientSocketFd == -1 ) {
            if( errno == EINTR ) 
                continue;

            if( errno != EAGAIN && errno != EWOULDBLOCK )
                printf("Could not accept a connection from a client: %s\n", strerror(errno));

            break;
        }

        struct ClientData* clientData = calloc(1, sizeof(struct ClientData));

        if( !clientData ) {
            printf("Cannot allocate memory for client data: %s\n", strerror(errno));
            
            close(clientSocketFd);
            continue;
        }

        clientData->socketFd = clientSocketFd;
        inet_ntop(AF_INET, &clientAddress.sin_addr, clientData->ip, sizeof(clientData->ip));
        clientData->port = ntohs(clientAddress.sin_port);
        clientData->reqBodyLength = -1;
        clientData->color = COLOR++;

        event->events = EPOLLIN;
        event->data.ptr = clientData;

        if( epoll_ctl(eventPollFd, EPOLL_CTL_ADD, clientSocketFd, event) == -1 ) {
            printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port,
                    clientData->color, strerror(errno));
            close(clientSocketFd);
            FREE_N_NULL(clientData);

            continue;
        }

        // Now that we've established a connection with a client, we're ready to receive data
        printf("Connected with the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m.\033[0m\n", clientData->color, clientData->ip, clientData->port, clientData->color);
    }
}

void ReadBytesFromClient(const int eventPollFd, struct ClientData** clientDataPtr)
{
    struct ClientData* clientData = *clientDataPtr;
    
    while( true ) {
        clientData->bytesReceived = recv(clientData->socketFd, &clientData->req[clientData->totalBytesReceived], sizeof(clientData->req)
                - clientData->totalBytesReceived, 0);

        if( clientData->bytesReceived == -1 ) {
            if( errno == EINTR )
                continue;

            if( errno == EAGAIN || errno == EWOULDBLOCK ) 
                break;

            printf("Could not read a message from the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip,
                    clientData->port, clientData->color, strerror(errno));
            
            ClientCleanup(eventPollFd, clientDataPtr); 
            break;
        } else if( clientData->bytesReceived == 0 ) {
            printf("Client %s:%u cut the connection.\n", clientData->ip, clientData->port);
            
            ClientCleanup(eventPollFd, clientDataPtr);                  
            break;
        }

        clientData->totalBytesReceived += (size_t) clientData->bytesReceived;

        if( clientData->totalBytesReceived > HTTP_HEADER_TO_BODY_SEP_LEN && clientData->reqBodyLength == -1 ) {
            char* headerEnd = memmem(clientData->req, clientData->totalBytesReceived, HTTP_HEADER_TO_BODY_SEP_STR, HTTP_HEADER_TO_BODY_SEP_LEN);

            if( headerEnd ) {
                // Header found, read Content-Length and continue
                *headerEnd = '\0';
                headerEnd += HTTP_HEADER_TO_BODY_SEP_LEN;
                
                const char* contentLength = strcasestr(clientData->req, HTTP_HEADER_CNTLEN_STR);
                
                if( !contentLength ) {
                    clientData->reqBodyLength = 0;
                    continue;
                }

                clientData->reqBodyLength = strtol(&contentLength[HTTP_HEADER_CNTLEN_LEN], nullptr, 10);
                
                if( clientData->reqBodyLength > (ssize_t) sizeof(clientData->req) ) {
                    clientData->reqBodyLength = -1;
                    clientData->totalBytesReceived = 0;
                
                    memset(clientData->req, 0, sizeof(clientData->req));
                    break;
                }

                size_t bytesToCopy = (size_t) (&clientData->req[clientData->totalBytesReceived] - headerEnd);

                if( bytesToCopy > 0 ) {
                    memmove(clientData->req, headerEnd, bytesToCopy); 

                    clientData->totalBytesReceived = bytesToCopy;
                    memset(&clientData->req[bytesToCopy], 0, sizeof(clientData->req) - bytesToCopy);
                }

                continue;
            }
        }

        if( clientData->totalBytesReceived < (size_t) clientData->reqBodyLength )
            continue;

        // Header read, now we read the rest of the request
        clientData->reqBodyLength = -1;
        clientData->totalBytesReceived = 0;
        
        printf("\033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, clientData->req);
        
        memset(clientData->req, 0, sizeof(clientData->req));
        
        break;
    }
}    

void WriteBytesToClient(const int eventPollFd, struct ClientData** clientDataPtr, struct epoll_event* event)
{
    struct ClientData* clientData = *clientDataPtr;

    if( !clientData )
        return;

    // Since HTTP(S) servers are required to respond back, I'll keep this as a placeholder
    while( true ) {
        clientData->bytesSent = send(clientData->socketFd, &clientData->res[clientData->totalBytesSent], (size_t) clientData->sentLen
                - clientData->totalBytesSent, 0);

        if( clientData->bytesSent == -1 ) {
            if( errno == EINTR )
                continue;

            if( errno == EAGAIN || errno == EWOULDBLOCK ) 
                break;
            
            printf("Could not send a message to the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip,
                    clientData->port, clientData->color, strerror(errno));    
            
            ClientCleanup(eventPollFd, clientDataPtr);                                
            break;
        }

        clientData->totalBytesSent += (size_t) clientData->bytesSent;

        if( clientData->totalBytesSent < (size_t) clientData->sentLen ) 
            continue;
        
        clientData->totalBytesSent = 0;

        // Data sent, now notify epoll about a possible receiving event
        event->events = EPOLLIN;
        event->data.ptr = clientData;
        
        break;
    }
}

void ClientCleanup(int eventPollFd, struct ClientData** dataPtr)
{
    const struct ClientData* data = *dataPtr;

    if( epoll_ctl(eventPollFd, EPOLL_CTL_DEL, data->socketFd, nullptr) == - 1 ) 
        printf("Could not unregister an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", data->color, data->ip, data->port, data->color, strerror(errno));

    close(data->socketFd);
    FREE_N_NULL(*dataPtr);
}
