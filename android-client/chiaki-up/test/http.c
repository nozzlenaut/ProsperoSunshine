// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>

#include <chiaki/http.h>
#include <stdio.h>
#include <string.h>
#if !defined(_WIN32) && !defined(__SWITCH__)
#include <sys/socket.h>
#include <unistd.h>

static MunitResult test_receive_bound(const MunitParameter params[], void *user)
{
	int sockets[2];
	munit_assert_int(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), ==, 0);
	char input[64];
	memset(input, 'X', sizeof(input));
	munit_assert_int(send(sockets[0], input, sizeof(input), 0), ==, sizeof(input));
	struct { char buffer[16]; char sentinel[16]; } guarded;
	memset(&guarded, 'Z', sizeof(guarded));
	size_t header_size = 0, received_size = 0;
	munit_assert_int(chiaki_recv_http_header(sockets[1], guarded.buffer, sizeof(guarded.buffer), &header_size, &received_size, NULL, 500), ==, CHIAKI_ERR_BUF_TOO_SMALL);
	munit_assert_size(received_size, ==, sizeof(guarded.buffer));
	for(size_t i = 0; i < sizeof(guarded.sentinel); i++)
		munit_assert_int(guarded.sentinel[i], ==, 'Z');
	close(sockets[0]); close(sockets[1]);
	return MUNIT_OK;
}
#endif

static char * const response_crlf =
		"HTTP/1.1 200 OK\r\n"
		"Content-type: text/html, text, plain\r\n"
		"Ultimate Ability: Gamer\r\n"
		"\r\n";

static char * const response_lf =
		"HTTP/1.1 200 Ok\n"
		"Content-type: text/html, text, plain\n"
		"Ultimate Ability:Gamer\n";

static void *test_http_response_parse_setup(const MunitParameter params[], void *user)
{
	const char *response = NULL;
	if(strcmp(params[0].value, "crlf") == 0)
		response = response_crlf;
	else if(strcmp(params[0].value, "lf") == 0)
		response = response_lf;
	return response ? strdup(response) : NULL;
}

static void test_http_response_parse_teardown(void *fixture)
{
	free(fixture);
}

static MunitResult test_http_response_parse(const MunitParameter params[], void *fixture)
{
	char *buf = fixture;
	ChiakiHttpResponse parsed_response;
	ChiakiErrorCode err = chiaki_http_response_parse(&parsed_response, buf, strlen(buf));
	munit_assert_int(err, ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(parsed_response.code, ==, 200);

	ChiakiHttpHeader *header = parsed_response.headers;
	munit_assert_ptr_not_null(header);
	munit_assert_string_equal(header->key, "Ultimate Ability");
	munit_assert_string_equal(header->value, "Gamer");

	header = header->next;
	munit_assert_ptr_not_null(header);
	munit_assert_string_equal(header->key, "Content-type");
	munit_assert_string_equal(header->value, "text/html, text, plain");

	header = header->next;
	munit_assert_ptr_null(header);

	chiaki_http_response_fini(&parsed_response);
	return MUNIT_OK;
}

static char *response_params[] = {
		"crlf", "lf", NULL
};

static MunitParameterEnum params[] = {
		{ "line ending", response_params },
		{ NULL, NULL }
};

MunitTest tests_http[] = {
#if !defined(_WIN32) && !defined(__SWITCH__)
	{ "/receive-bound", test_receive_bound, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
#endif
	{
		"/response_parse",
		test_http_response_parse,
		test_http_response_parse_setup,
		test_http_response_parse_teardown,
		MUNIT_TEST_OPTION_NONE,
		params
	},
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};