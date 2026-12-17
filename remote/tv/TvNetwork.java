package org.modulez.tv;

import org.json.*;
import java.io.*;
import java.net.*;
import java.security.MessageDigest;
import java.security.cert.*;
import java.util.*;
import java.security.SecureRandom;
import java.nio.charset.StandardCharsets;
import javax.net.ssl.*;

final class TvNetwork {

    static class Player {
        final String host, pin, name;

        Player(String host, String pin, String name) {
            this.host = host;
            this.pin = pin;
            this.name = name;
        }
    }

    static List<Player> discover() throws Exception {
        Map<String, Player> found = new LinkedHashMap<>();

        byte[] query = "MODULEZ-TV-DISCOVER-1".getBytes(
                StandardCharsets.US_ASCII);

        Set<InetAddress> broadcasts = new LinkedHashSet<>();

        broadcasts.add(InetAddress.getByName("255.255.255.255"));

        Enumeration<NetworkInterface> interfaces =
                NetworkInterface.getNetworkInterfaces();

        while (interfaces != null && interfaces.hasMoreElements()) {
            NetworkInterface iface = interfaces.nextElement();

            if (!iface.isUp() || iface.isLoopback())
                continue;

            for (InterfaceAddress address : iface.getInterfaceAddresses()) {
                if (address.getBroadcast() != null)
                    broadcasts.add(address.getBroadcast());
            }
        }

        try (DatagramSocket socket = new DatagramSocket()) {
            socket.setBroadcast(true);
            socket.setSoTimeout(400);

            long started = android.os.SystemClock.elapsedRealtime();
            long nextSend = 0;

            while (android.os.SystemClock.elapsedRealtime()
                        - started < 3000) {

                long now = android.os.SystemClock.elapsedRealtime();

                if (now >= nextSend) {
                    for (InetAddress address : broadcasts) {
                        try {
                            socket.send(new DatagramPacket(
                                    query, query.length,
                                    address, 48789));
                        } catch (IOException ignored) {}
                    }

                    nextSend = now + 1000;
                }

                byte[] buffer = new byte[512];
                DatagramPacket packet =
                        new DatagramPacket(buffer, buffer.length);

                try {
                    socket.receive(packet);
                } catch (SocketTimeoutException ex) {
                    continue;
                }

                String reply = new String(
                        packet.getData(), 0, packet.getLength(),
                        StandardCharsets.UTF_8);

                String[] fields = reply.split("[|]", 4);

                if (fields.length != 4 ||
                    !fields[0].equals("MODULEZ-TV1") ||
                    !fields[1].equals(packet.getAddress().getHostAddress()) ||
                    !fields[2].matches("[0-9a-f]{64}"))
                    continue;

                if (found.size() < 20)
                    found.put(fields[1], new Player(
                            fields[1], fields[2], fields[3]));
            }
        }

        return new ArrayList<>(found.values());
    }

    private static String hex(byte[] bytes) {
        StringBuilder result = new StringBuilder();

        for (byte b : bytes)
            result.append(String.format(Locale.US, "%02x", b & 255));

        return result.toString();
    }

    static String newPairingKey() {
        byte[] key = new byte[32];
        new SecureRandom().nextBytes(key);
        return hex(key);
    }

    static String verificationCode(String pin, String key)
            throws Exception {

        String input = "MODULEZ-TV1|" + pin + "|" + key;

        String hash = hex(MessageDigest.getInstance("SHA-256")
                .digest(input.getBytes(StandardCharsets.UTF_8)));

        return hash.substring(0, 4) + " " +
               hash.substring(4, 8) + " " +
               hash.substring(8, 12);
    }


    static class Session {
        final String host, pin, token;
        Session(String host, String pin, String token) {
            this.host = host; this.pin = pin; this.token = token;
        }
    }

    static class HttpError extends IOException {
        final int status;
        HttpError(int status) { super("Player returned " + status); this.status = status; }
    }

    private static String digest(X509Certificate certificate) throws CertificateException {
        try {
            StringBuilder out = new StringBuilder();
            for (byte b : MessageDigest.getInstance("SHA-256").digest(certificate.getEncoded()))
                out.append(String.format(Locale.US, "%02x", b & 255));
            return out.toString();
        } catch (Exception ex) { throw new CertificateException(ex); }
    }

    static JSONObject call(Session s, String path, String method, String secret,
                                   int value, long revision) throws Exception {
        final String[] fullPin = new String[1];
        X509TrustManager trust = new X509TrustManager() {
            public void checkClientTrusted(X509Certificate[] chain, String auth) throws CertificateException {
                throw new CertificateException("Client certificate unsupported");
            }
            public X509Certificate[] getAcceptedIssuers() { return new X509Certificate[0]; }
            public void checkServerTrusted(X509Certificate[] chain, String auth) throws CertificateException {
                if (chain == null || chain.length == 0) throw new CertificateException("Missing certificate");
                String fingerprint = digest(chain[0]);
                if (!fingerprint.startsWith(s.pin)) throw new CertificateException("Pairing fingerprint changed");
                fullPin[0] = fingerprint;
            }
        };
        SSLContext tls = SSLContext.getInstance("TLS");
        tls.init(null, new TrustManager[]{trust}, null);
        HttpsURLConnection c = (HttpsURLConnection)new URL("https", s.host, 48788, path)
                .openConnection(Proxy.NO_PROXY);
        try {
            c.setSSLSocketFactory(tls.getSocketFactory());
            // The code on the player authenticates its self-signed certificate.
            c.setHostnameVerifier((host, ssl) -> host.equals(s.host));
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(3500); c.setReadTimeout(5000);
            c.setUseCaches(false); c.setRequestMethod(method);
            if (secret != null) c.setRequestProperty("X-Pair-Code", secret);
            if (!s.token.isEmpty()) c.setRequestProperty("X-Remote-Token", s.token);
            if (value >= 0) c.setRequestProperty("X-Value", Integer.toString(value));
            if (revision >= 0) c.setRequestProperty("X-Revision", Long.toString(revision));
            int result = c.getResponseCode();
            if (result < 200 || result >= 300) throw new HttpError(result);
            if (result == 204) return new JSONObject();
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            try (InputStream input = c.getInputStream()) {
                byte[] buffer = new byte[8192]; int n;
                while ((n = input.read(buffer)) != -1) bytes.write(buffer, 0, n);
            }
            JSONObject obj = new JSONObject(bytes.toString("UTF-8"));
            if (secret != null) obj.put("pin", fullPin[0]);
            if (c.getHeaderField("X-Fullscreen")!=null) obj.put("fullscreen","1".equals(c.getHeaderField("X-Fullscreen")));
            return obj;
        } finally { c.disconnect(); }
    }


    static HttpsURLConnection audioConnection(Session s)
            throws Exception {

        // Streaming is only permitted after successful pairing.
        if (s.token.isEmpty() || !s.pin.matches("[0-9a-f]{64}"))
            throw new IOException("Pair with Modulez Player first.");

        X509TrustManager trust = new X509TrustManager() {
            public void checkClientTrusted(
                    X509Certificate[] chain, String auth)
                    throws CertificateException {
                throw new CertificateException(
                        "Client certificate unsupported");
            }

            public X509Certificate[] getAcceptedIssuers() {
                return new X509Certificate[0];
            }

            public void checkServerTrusted(
                    X509Certificate[] chain, String auth)
                    throws CertificateException {

                if (chain == null || chain.length == 0)
                    throw new CertificateException("Missing certificate");

                if (!digest(chain[0]).equals(s.pin))
                    throw new CertificateException(
                            "Player certificate changed");

                chain[0].checkValidity();
            }
        };

        SSLContext tls = SSLContext.getInstance("TLS");

        tls.init(null, new TrustManager[]{trust}, null);

        HttpsURLConnection connection =
                (HttpsURLConnection)new URL(
                    "https", s.host, 48788, "/audio/pcm")
                    .openConnection(Proxy.NO_PROXY);

        connection.setSSLSocketFactory(tls.getSocketFactory());
        connection.setHostnameVerifier(
                (host, ssl) -> host.equals(s.host));

        connection.setInstanceFollowRedirects(false);
        connection.setUseCaches(false);
        connection.setConnectTimeout(3500);
        connection.setReadTimeout(5000);
        connection.setRequestMethod("GET");
        connection.setRequestProperty("X-Remote-Token", s.token);

        return connection;
    }
}
