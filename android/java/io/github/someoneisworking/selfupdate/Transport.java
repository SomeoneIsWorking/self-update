package io.github.someoneisworking.selfupdate;

import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.SocketTimeoutException;
import java.net.URL;

/** One GET over Android's own HTTP client, so that the system's certificates are the ones trusted. */
final class Transport {
    private static final int CONNECT_MILLISECONDS = 10000;
    /** Short, so that a request can be ended; a stall is this many of them in a row. */
    private static final int READ_MILLISECONDS = 500;
    private static final int STALLS = 40;
    private static final int REDIRECTS = 5;
    private static final int BUFFER = 1 << 16;

    /** The status, 0 when none arrived, and what went wrong. */
    int status;
    String error = "";

    private Transport() {
    }

    /** Native code's side of one request, `request` naming it. False ends it. */
    private static native boolean body(long request, byte[] data, int length);

    private static native boolean stopped(long request);

    static Transport get(String address, boolean plain, long from, long request) {
        Transport answer = new Transport();
        try {
            answer.perform(new URL(address), plain, from, request);
        } catch (IOException | RuntimeException failure) {
            answer.error = failure instanceof SocketTimeoutException
                    ? "GitHub does not answer"
                    : "no connection to GitHub (" + failure.getClass().getSimpleName() + ")";
        }
        return answer;
    }

    private void perform(URL address, boolean plain, long from, long request) throws IOException {
        URL next = address;
        for (int hops = 0; hops <= REDIRECTS; ++hops) {
            if (!"https".equals(next.getProtocol()) && !plain) {
                error = "the address is not https";
                return;
            }
            HttpURLConnection connection = (HttpURLConnection) next.openConnection();
            try {
                connection.setConnectTimeout(CONNECT_MILLISECONDS);
                connection.setReadTimeout(CONNECT_MILLISECONDS);
                // Each address on the way is looked at above.
                connection.setInstanceFollowRedirects(false);
                connection.setRequestProperty("User-Agent", "self-update");
                // Asked for by hand, so that what arrives is the file as it lies there.
                connection.setRequestProperty("Accept-Encoding", "identity");
                if (from != 0) {
                    connection.setRequestProperty("Range", "bytes=" + from + "-");
                }
                status = connection.getResponseCode();
                String to = connection.getHeaderField("Location");
                if (status / 100 == 3 && to != null) {
                    next = new URL(next, to);
                    continue;
                }
                if (status == (from == 0 ? HttpURLConnection.HTTP_OK : HttpURLConnection.HTTP_PARTIAL)) {
                    connection.setReadTimeout(READ_MILLISECONDS);
                    read(connection, request);
                }
                return;
            } finally {
                connection.disconnect();
            }
        }
        error = "GitHub sends the request in circles";
    }

    private void read(HttpURLConnection connection, long request) throws IOException {
        byte[] buffer = new byte[BUFFER];
        int stalls = 0;
        long arrived = 0;
        try (InputStream in = connection.getInputStream()) {
            while (!stopped(request)) {
                int length;
                try {
                    length = in.read(buffer);
                } catch (SocketTimeoutException slow) {
                    if (++stalls >= STALLS) {
                        throw slow;
                    }
                    continue;
                }
                if (length < 0) {
                    // An older Android gives a body that broke off as a whole one.
                    String promised = connection.getHeaderField("Content-Length");
                    if (promised != null && Long.parseLong(promised) != arrived) {
                        error = "the connection broke off";
                    }
                    return;
                }
                stalls = 0;
                arrived += length;
                if (!body(request, buffer, length)) {
                    break;
                }
            }
        }
        error = "the request was ended";
    }
}
