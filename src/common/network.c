#define _GNU_SOURCE
/*
 * network.c — IPv4/TCP socket layer and stream I/O.
 * Wraps socket/bind/listen/accept/connect/send/recv so the rest of the
 * system does not call them directly. send_all/recv_all guarantee complete
 * transfers; message framing lives in protocol.c.
 */
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/time.h>
#include<arpa/inet.h>
#include "../../include/common/network.h"



/* Creates a socket, sets SO_REUSEADDR, binds to INADDR_ANY and starts listening. */
int net_listen(uint16_t port){
	int net_fd;
	struct sockaddr_in address;
	socklen_t addrlen = sizeof(address);

	if((net_fd = socket(PF_INET, SOCK_STREAM, 0))<0){
		perror("net_listen:socket");
		return -1;	
	}
	int opt = 1;
	if(setsockopt(net_fd, SOL_SOCKET, SO_REUSEADDR , &opt, sizeof(opt))){
		perror("net_listen:setsockopt");
		close(net_fd);
		return -1;
	}

	/* Listens on all interfaces; the .conf ip only goes into the NodeID. */
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_ANY);
	address.sin_port = htons(port);

	if((bind(net_fd, (struct sockaddr*)&address, addrlen) < 0)){
		perror("net_listen:bind");
		close(net_fd);
		return -1;	
	}

	if(listen(net_fd, 128) < 0){
		perror("net_listen:listen");
		close(net_fd);
		return -1;
	}

	return net_fd;

}




/* Creates a socket and connects to host_addr (dotted-decimal IPv4) on the given port. */
int net_connect(const char* host_addr, uint16_t port){
	int net_fd;
	struct sockaddr_in address;
	socklen_t addrlen = sizeof(address);

	if((net_fd = socket(PF_INET, SOCK_STREAM, 0))<0){
		perror("net_connect:socket");
		return -1;	
	}

	address.sin_family = AF_INET;
	address.sin_port = htons(port);

	int inet_ret;
	if(( inet_ret = inet_pton(AF_INET, host_addr, &address.sin_addr)) != 1){
		if(inet_ret == 0) perror("net_connect:inet_pton # reason: Invalid input presentation");
		else perror("net_connect:inet_pton");
		close(net_fd);
		return -1;
	}

	if(connect(net_fd, (struct sockaddr*)&address, addrlen) < 0){
		perror("net_connect:connect");
		close(net_fd);
		return -1;
	}

	return net_fd;
}

/* Like net_connect, but gives up on connect after timeout_ms. */
int net_connect_timeout(const char* host_addr, uint16_t port, int timeout_ms){
	int net_fd;
	int flags;
	int err = 0;
	socklen_t errlen = sizeof(err);
	struct sockaddr_in address;
	struct pollfd pfd;
	int rc;

	if(timeout_ms <= 0)
		return net_connect(host_addr, port);

	if((net_fd = socket(PF_INET, SOCK_STREAM, 0))<0){
		perror("net_connect_timeout:socket");
		return -1;
	}

	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons(port);
	if(inet_pton(AF_INET, host_addr, &address.sin_addr) != 1){
		perror("net_connect_timeout:inet_pton");
		close(net_fd);
		return -1;
	}

	/* non-blocking connect: the poll below enforces the deadline. */
	flags = fcntl(net_fd, F_GETFL, 0);
	if(flags < 0 || fcntl(net_fd, F_SETFL, flags | O_NONBLOCK) < 0){
		perror("net_connect_timeout:fcntl");
		close(net_fd);
		return -1;
	}

	if(connect(net_fd, (struct sockaddr*)&address, sizeof(address)) < 0){
		if(errno != EINPROGRESS){
			perror("net_connect_timeout:connect");
			close(net_fd);
			return -1;
		}
		pfd.fd = net_fd;
		pfd.events = POLLOUT;
		pfd.revents = 0;
		do{
			rc = poll(&pfd, 1, timeout_ms);
		}while(rc < 0 && errno == EINTR);
		if(rc <= 0){
			if(rc == 0)
				fprintf(stderr, "net_connect_timeout:connect: timed out (%d ms)\n", timeout_ms);
			else
				perror("net_connect_timeout:poll");
			close(net_fd);
			return -1;
		}
		if(getsockopt(net_fd, SOL_SOCKET, SO_ERROR, &err, &errlen) < 0 || err != 0){
			errno = err;
			perror("net_connect_timeout:connect");
			close(net_fd);
			return -1;
		}
	}

	if(fcntl(net_fd, F_SETFL, flags) < 0){
		perror("net_connect_timeout:fcntl");
		close(net_fd);
		return -1;
	}
	return net_fd;
}

/* Timeout for send and recv on a connected socket. 0 removes the timeout. */
int net_set_timeout(int fd, int timeout_ms){
	struct timeval tv;

	if(timeout_ms < 0)
		return -1;
	tv.tv_sec = timeout_ms / 1000;
	tv.tv_usec = (timeout_ms % 1000) * 1000;
	if(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0 ||
	   setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0){
		perror("net_set_timeout:setsockopt");
		return -1;
	}
	return 0;
}

/* Accepts a pending connection; returns the remote address in out_addr. */
int net_accept(int listen_fd, struct sockaddr_in* out_addr){
	socklen_t addrlen = sizeof(*out_addr);
	int out_fd;
	if((out_fd = accept(listen_fd, (struct sockaddr*)out_addr, &addrlen))<0){
		perror("net_accept:accept");
		return -1;
	}
	return out_fd;
}

int net_close(int fd){
	if(close(fd)<0){
		perror("net_close");
		return -1;
	}
	return 0;
}


/* Sends all buf_size bytes, repeating send until the buffer is drained. */
int send_all(int fd, const uint8_t* buffer, uint32_t buf_size){
	uint32_t remaining = buf_size;
	ssize_t sent;
	const uint8_t* ptr = buffer;

	/* send may write less than requested: advance the pointer and retry. */
	while(remaining > 0){

		/* MSG_NOSIGNAL: a closed peer returns EPIPE instead of killing the process with SIGPIPE. */
		if((sent = send(fd, ptr, remaining, MSG_NOSIGNAL))<0){
			if(errno == EINTR)
				continue;
			perror("send_all:send");
			return NET_ERROR;
		}
		remaining -= sent;
		ptr += sent;

	}
	return NET_OK;
}

/* Receives exactly buf_size bytes; distinguishes EOF (NET_CLOSED) from errors. */
int recv_all(int fd, uint8_t* buffer, uint32_t buf_size){
	uint32_t remaining = buf_size;
	ssize_t received;
	uint8_t* ptr = buffer;

	while(remaining > 0){

		if((received = recv(fd, ptr, remaining, 0))<=0){
			if(received == 0) return NET_CLOSED; /* remote closed the connection */
			if(errno == EINTR)
				continue;
			perror("recv_all:received");
			return NET_ERROR;
		}

		remaining -= received;
		ptr += received;

	}
	return NET_OK;
}

