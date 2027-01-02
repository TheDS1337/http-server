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
#include <assert.h>

#define FREE_N_NULL(x) { free(x); x = nullptr; }

#define MAX_EVENTS 10
#define REQ_BUFFER_SIZE 1500
#define RES_BUFFER_SIZE 1500

#define HTTP_HEADER_TO_BODY_SEP_STR "\r\n\r\n"
#define HTTP_HEADER_TO_BODY_SEP_LEN 4

#define HTTP_HEADER_CNTLEN_STR "\r\ncontent-length: "
#define HTTP_HEADER_CNTLEN_LEN 18

#define HTTP_HEADER_TRANSENC_STR "\r\ntransfer-encoding: "
#define HTTP_HEADER_TRANSENC_LEN 21

enum ReadResult {
    ReadResult_Error = -1,
    ReadResult_Closed,
    ReadResult_Incomplete,
    ReadResult_Complete
};

enum WriteResult {
    WriteResult_Error = -1,
    WriteResult_Incomplete,
    WriteResult_Complete
};

enum ParseResult {
    ParseResult_Error = -1,
    ParseResult_Incomplete,
    ParseResult_NoBody,
    ParseResult_Body
};

enum FormatResult {
    FormatResult_Error = -1,
    FormatResult_Success
};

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
    ssize_t resLength;
    int color;
};

struct ServerData CreateServer(const char* ip, uint16_t port);
void AcceptClients(const int serverSocketFd, const int eventPollFd, struct epoll_event* event);
enum ReadResult ReadBytesFromClient(struct ClientData* clientData);
enum WriteResult WriteBytesToClient(struct ClientData* clientData);
enum ParseResult ParseHTTPRequest(char* req, size_t reqMaxLength, ssize_t* reqBodyLength, size_t* totalBytesReceived);
enum FormatResult FormatHTTPResponse(char* res, size_t resMaxLength, ssize_t* resLength);

int COLOR = 0x02;

int main(int argC, const char* args[])
{
    if( argC != 2 ) {
        printf("The server should be launched with a ip:port in mind.\n");
        return EXIT_FAILURE;
    };

    char socketAddress[INET_ADDRSTRLEN /* IP + \0 */ + 1 /* COLON */ + 5 /* PORT */];
    if( snprintf(socketAddress, sizeof(socketAddress), "%s", args[1]) >= (ssize_t) sizeof(socketAddress) ) {
        printf("Not enough memory allocated for holding the address.\n");
        return EXIT_FAILURE;
    }
     
    // Extract the ip and port from the longer socket address
    char* colon = strchr(socketAddress, ':');

    if( !colon ) {
        printf("Incorrect host:port format.\n");
        return EXIT_FAILURE;
    }

    *colon++ = '\0';

    const char* ip = socketAddress;

    char* end;
    const ssize_t port = strtol(colon, &end, 10);

    // Super large values or didn't convert somehow (for example if there's no digit at all)
    errno = 0;
    if( errno == ERANGE || end == colon || *end != '\0' ) {
        printf("Incorrect port number: %s.\n", colon);
        return EXIT_FAILURE;
    }

    if( port < 0 ) {
        printf("The port cannot be negative.\n");
        return EXIT_FAILURE;
    }

    if( port > UINT16_MAX ) {
        printf("Too big of a port number.\n");
        return EXIT_FAILURE;
    }

    const struct ServerData serverData = CreateServer(ip, (uint16_t) port); 
    const int socketFd = serverData.socketFd;

    // Now that we are ready to accept connections, let's create an event poll instance, and
    //  register our first event
    const int eventPollFd = epoll_create1(EPOLL_CLOEXEC);

    if( eventPollFd == - 1 ) {
        printf("Could not create an event poll: %s\n", strerror(errno));
        
        close(socketFd);
        return EXIT_FAILURE;
    }


    struct epoll_event event = {
        .events = EPOLLIN,
        .data = { .ptr = (void *) &serverData }
    };

    if( epoll_ctl(eventPollFd, EPOLL_CTL_ADD, socketFd, &event) == -1 ) {
        printf("Could not register an event for the server: %s\n", strerror(errno));
        
        close(eventPollFd);
        close(socketFd);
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
                bool shouldCleanup = false;

                if( firedEvent & EPOLLIN )
                {
                    switch( ReadBytesFromClient(clientData) ) {
                        case ReadResult_Incomplete:
                            break;
                        case ReadResult_Complete:
                            // Request finished, only now I can interpretate it and respond                   
                            if( FormatHTTPResponse(clientData->res, sizeof(clientData->res), &clientData->resLength) == FormatResult_Success ) {
                                // Data read, now notify epoll about a possible sending event
                                event = (struct epoll_event) {
                                    .events = EPOLLOUT,
                                    .data = { .ptr = clientData }
                                };

                                if( epoll_ctl(eventPollFd, EPOLL_CTL_MOD, clientData->socketFd, &event) == - 1 ) {
                                    printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color,
                                            clientData->ip, clientData->port, clientData->color, strerror(errno));
                                    shouldCleanup = true;
                                } else {
                                    clientData->reqBodyLength = -1;
                                    clientData->totalBytesReceived = 0;

                                    memset(clientData->req, 0, sizeof(clientData->req));
                                }
                            } else {
                                printf("Unexpected formatting error while preparing a response for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m\n", clientData->color,
                                            clientData->ip, clientData->port, clientData->color);
                                shouldCleanup = true;
                            }

                            break;
                        default:
                            shouldCleanup = true;
                    };
                }
                
                if( !shouldCleanup && firedEvent & EPOLLOUT ) {
                    switch( WriteBytesToClient(clientData) ) {
                        case WriteResult_Incomplete:
                            break;
                        default:
                            shouldCleanup = true;
                    }
                }
                
                if( firedEvent & (EPOLLHUP|EPOLLERR) ) 
                    shouldCleanup = true;

                if( shouldCleanup ) {
                    if( epoll_ctl(eventPollFd, EPOLL_CTL_DEL, clientData->socketFd, nullptr) == - 1 ) 
                        printf("Could not unregister an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color,
                                clientData->ip, clientData->port, clientData->color, strerror(errno));

                    close(clientData->socketFd);
                    FREE_N_NULL(clientData);
                }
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

        if( !inet_ntop(AF_INET, &clientAddress.sin_addr, clientData->ip, sizeof(clientData->ip)) ) {
            printf("Could not get the ip address of a client: %s\n", strerror(errno));

            close(clientSocketFd);
            FREE_N_NULL(clientData);
            continue;
        }

        clientData->socketFd = clientSocketFd;
        clientData->port = ntohs(clientAddress.sin_port);
        clientData->reqBodyLength = -1;
        clientData->color = COLOR++;

        event->events = EPOLLIN;
        event->data.ptr = clientData;

        if( epoll_ctl(eventPollFd, EPOLL_CTL_ADD, clientSocketFd, event) == -1 ) {
            printf("Could not register an event for the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color,
                    clientData->ip, clientData->port, clientData->color, strerror(errno));
            close(clientSocketFd);
            FREE_N_NULL(clientData);

            continue;
        }

        // Now that we've established a connection with a client, we're ready to receive data
        printf("Connected with the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m.\033[0m\n", clientData->color, clientData->ip, clientData->port,
                clientData->color);
    }
}

enum ReadResult ReadBytesFromClient(struct ClientData* clientData)
{
    while( true ) {
        size_t availableSpace = sizeof(clientData->req) - clientData->totalBytesReceived;

        if( availableSpace == 0 )
            return ReadResult_Error;

        clientData->bytesReceived = recv(clientData->socketFd, &clientData->req[clientData->totalBytesReceived], availableSpace, 0);

        if( clientData->bytesReceived == -1 ) {
            if( errno == EINTR )
                continue;

            if( errno == EAGAIN || errno == EWOULDBLOCK ) 
                return ReadResult_Incomplete;

            printf("Could not read a message from the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip,
                    clientData->port, clientData->color, strerror(errno));            
            return ReadResult_Error;
        } else if( clientData->bytesReceived == 0 ) {
            printf("Client %s:%u cut the connection.\n", clientData->ip, clientData->port);     
            return ReadResult_Closed;
        }

        clientData->totalBytesReceived += (size_t) clientData->bytesReceived;

        if( clientData->reqBodyLength == -1 ) {
            // Reading req type, headers etc...
            // Some HTTP requests (like GET for example) do not necessairly have a body, stop reading further
            switch( ParseHTTPRequest(clientData->req, sizeof(clientData->req), &clientData->reqBodyLength, &clientData->totalBytesReceived) ) {
                case ParseResult_Error:
                    return ReadResult_Error;
                case ParseResult_Incomplete:
                    break;
                case ParseResult_NoBody:
                    return ReadResult_Complete;

                case ParseResult_Body:
                    if( clientData->totalBytesReceived == (size_t) clientData->reqBodyLength )
                        return ReadResult_Complete;
            }
        } else {
            // Reading from the body (if it exists)
            if( clientData->totalBytesReceived < (size_t) clientData->reqBodyLength )
                continue;

            printf("\033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip, clientData->port, clientData->color, clientData->req);   
            break;
        }
    }

    return ReadResult_Complete;
}

enum WriteResult WriteBytesToClient(struct ClientData* clientData)
{
    while( true ) {
        clientData->bytesSent = send(clientData->socketFd, &clientData->res[clientData->totalBytesSent], (size_t) clientData->resLength
                - clientData->totalBytesSent, MSG_NOSIGNAL);

        if( clientData->bytesSent == -1 ) {
            if( errno == EINTR )
                continue;

            if( errno == EAGAIN || errno == EWOULDBLOCK ) 
                return WriteResult_Incomplete;

            printf("Could not send a message to the client \033[38;5;%d;1;4m%s:%u\033[0;38;5;%d;1m:\033[0m %s\n", clientData->color, clientData->ip,
                    clientData->port, clientData->color, strerror(errno));    
                                            
            return WriteResult_Error;
        } else if( clientData->bytesSent == 0 )
            return WriteResult_Error;

        clientData->totalBytesSent += (size_t) clientData->bytesSent;

        if( clientData->totalBytesSent < (size_t) clientData->resLength ) 
            continue;
        
        clientData->totalBytesSent = 0;        
        break;
    }

    return WriteResult_Complete;
}

enum ParseResult ParseHTTPRequest(char* req, size_t reqMaxLength, ssize_t* reqBodyLength, size_t* totalBytesReceived)
{
    char* bodySeparator = memmem(req, *totalBytesReceived, HTTP_HEADER_TO_BODY_SEP_STR, HTTP_HEADER_TO_BODY_SEP_LEN);
    
    if( !bodySeparator )
        return ParseResult_Incomplete;

    // Headers fully transmitted
    *bodySeparator = '\0';
    
    const char* contentLength = strcasestr(req, HTTP_HEADER_CNTLEN_STR);
    const char* transferEncoding = strcasestr(req, HTTP_HEADER_TRANSENC_STR);

    if( contentLength && transferEncoding )
        return ParseResult_Error;
    
    if( contentLength ) {
        char* end;
        const ssize_t contentLengthInt = strtol(&contentLength[HTTP_HEADER_CNTLEN_LEN], &end, 10);

        // Super large values or didn't convert somehow (for example if there's no digit at all)
        errno = 0;
        if( errno == ERANGE || end == &contentLength[HTTP_HEADER_CNTLEN_LEN] || *end != '\0' )
            return ParseResult_Error;

        // Negative number, or if there's not enough space to process the whole body, why even bother?
        if( contentLengthInt < 0 || contentLengthInt > (ssize_t) reqMaxLength )
            return ParseResult_Error; 
        else if( contentLengthInt == 0 )
            return ParseResult_NoBody;

        // In case we read extra bytes from the body, move these bytes to the beginning of the req buffer and empty the rest,
        //      we'll read the body into req starting from here.

        bodySeparator += HTTP_HEADER_TO_BODY_SEP_LEN;
        size_t bytesToCopy = (size_t) (&req[*totalBytesReceived] - bodySeparator);

        if( bytesToCopy != 0 ) {
            // If for any reason, we read more than just the body
            if( bytesToCopy > (size_t) contentLengthInt )
                bytesToCopy = (size_t) contentLengthInt;

            memmove(req, bodySeparator, bytesToCopy);
            memset(&req[bytesToCopy], 0, reqMaxLength - bytesToCopy);
        }

        *reqBodyLength = contentLengthInt;
        *totalBytesReceived = bytesToCopy;

        return ParseResult_Body;
    } else if( transferEncoding ) {
        // Todo: Add support for transfer-encoding
        return ParseResult_Error;
    }

    return ParseResult_NoBody;
}

enum FormatResult FormatHTTPResponse(char* res, size_t resMaxLength, ssize_t* resLength)
{
    const char* body = "Hello world";
    const ssize_t len = snprintf(res, resMaxLength, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n"
                        "Content-Length: %zu\r\nConnection: close%s%s", strlen(body), HTTP_HEADER_TO_BODY_SEP_STR, body);
 
    if( len < 0 || (size_t) len >= resMaxLength )
        return FormatResult_Error;
    
    *resLength = len;
    return FormatResult_Success;
}