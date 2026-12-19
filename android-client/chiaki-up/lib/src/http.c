// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <chiaki/http.h>
#include <chiaki/time.h>
#include <limits.h>

#include <stdbool.h>
#include <string.h>

#if _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

CHIAKI_EXPORT void chiaki_http_header_free(ChiakiHttpHeader *header)
{
	while(header)
	{
		ChiakiHttpHeader *cur = header;
		header = header->next;
		free(cur);
	}
}

CHIAKI_EXPORT ChiakiErrorCode chiaki_http_header_parse(ChiakiHttpHeader **header, char *buf, size_t buf_size)
{
	*header = NULL;
#define FAIL(reason) do { chiaki_http_header_free(*header); return (reason); } while(0);
	char *key_ptr = buf;
	char *value_ptr = NULL;

	for(char *end = buf + buf_size; buf<end; buf++)
	{
		char c = *buf;
		if(!c)
			break;

		if(!value_ptr)
		{
			if(c == ':')
			{
				if(key_ptr == buf)
					FAIL(CHIAKI_ERR_INVALID_DATA);
				*buf = '\0';
				buf++;
				if(buf == end)
					FAIL(CHIAKI_ERR_INVALID_DATA);
				if(*buf == ' ')
					buf++;
				if(buf == end)
					FAIL(CHIAKI_ERR_INVALID_DATA);
				value_ptr = buf;
			}
			else if(c == '\r' || c == '\n')
			{
				if(key_ptr + 1 < buf) // no : encountered yet
					FAIL(CHIAKI_ERR_INVALID_DATA);
				key_ptr = buf + 1;
			}
		}
		else
		{
			if(c == '\r' || c == '\n')
			{
				if(value_ptr == buf) // empty value
					FAIL(CHIAKI_ERR_INVALID_DATA);

				*buf = '\0';
				ChiakiHttpHeader *entry = malloc(sizeof(ChiakiHttpHeader));
				if(!entry)
					FAIL(CHIAKI_ERR_MEMORY);
				entry->key = key_ptr;
				entry->value = value_ptr;
				entry->next = *header;
				*header = entry;

				key_ptr = buf + 1;
				value_ptr = NULL;
			}
		}
	}
	return CHIAKI_ERR_SUCCESS;
#undef FAIL
}

CHIAKI_EXPORT void chiaki_http_response_fini(ChiakiHttpResponse *response)
{
	if(!response)
		return;
	chiaki_http_header_free(response->headers);
}

CHIAKI_EXPORT ChiakiErrorCode chiaki_http_response_parse(ChiakiHttpResponse *response, char *buf, size_t buf_size)
{
	static const char *http_version = "HTTP/1.1 ";
	static const size_t http_version_size = 9;

	if(buf_size < http_version_size)
		return CHIAKI_ERR_INVALID_DATA;

	if(strncmp(buf, http_version, http_version_size) != 0)
		return CHIAKI_ERR_INVALID_DATA;

	buf += http_version_size;
	buf_size -= http_version_size;

	char *line_end = memchr(buf, '\n', buf_size);
	if(!line_end)
		return CHIAKI_ERR_INVALID_DATA;
	size_t line_length = (line_end - buf) + 1;
	if(buf_size <= line_length)
		return CHIAKI_ERR_INVALID_DATA;
	if(line_length > 1 && *(line_end - 1) == '\r')
		*(line_end - 1) = '\0';
	else
		*line_end = '\0';

	char *endptr;
	response->code = (int)strtol(buf, &endptr, 10);
	if(response->code == 0)
		return CHIAKI_ERR_INVALID_DATA;

	buf += line_length;
	buf_size -= line_length;

	return chiaki_http_header_parse(&response->headers, buf, buf_size);
}

CHIAKI_EXPORT ChiakiErrorCode chiaki_recv_http_header(int sock, char *buf, size_t buf_size, size_t *header_size, size_t *received_size, ChiakiStopPipe *stop_pipe, uint64_t timeout_ms)
{
	int nl_state = 0;
	static const int transitions_r[] = { 1, 1, 3, 1 };
	static const int transitions_n[] = { 0, 2, 0, 4 };
	uint64_t started = chiaki_time_now_monotonic_ms();
	*received_size = 0;
	*header_size = 0;
	while(*received_size < buf_size)
	{
		if(stop_pipe)
		{
			uint64_t elapsed = chiaki_time_now_monotonic_ms() - started;
			if(timeout_ms != UINT64_MAX && elapsed >= timeout_ms)
				return CHIAKI_ERR_TIMEOUT;
			uint64_t remaining = timeout_ms == UINT64_MAX ? UINT64_MAX : timeout_ms - elapsed;
			ChiakiErrorCode err = chiaki_stop_pipe_select_single(stop_pipe, sock, false, remaining);
			if(err != CHIAKI_ERR_SUCCESS)
				return err;
		}

		size_t available = buf_size - *received_size;
		size_t offset = *received_size;
		int received;
		do
		{
			received = (int)recv(sock, buf + offset, (int)(available > INT_MAX ? INT_MAX : available), 0);
#if _WIN32
		} while(false);
#else
		} while(received < 0 && errno == EINTR);
#endif
		if(received <= 0)
			return received == 0 ? CHIAKI_ERR_DISCONNECTED : CHIAKI_ERR_NETWORK;
		*received_size += (size_t)received;
		for(size_t i = offset; i < *received_size; i++)
		{
			switch(buf[i])
			{
				case '\r': nl_state = transitions_r[nl_state]; break;
				case '\n': nl_state = transitions_n[nl_state]; break;
				default: nl_state = 0; break;
			}
			if(nl_state == 4)
			{
				*header_size = i + 1;
				return CHIAKI_ERR_SUCCESS;
			}
		}
	}
	// Never read beyond the supplied buffer if a fragmented header is too long.
	return CHIAKI_ERR_BUF_TOO_SMALL;
}
