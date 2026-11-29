// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Checks a video message Avernella would send (written by build/test-media
 * -p /media/export-video) with LINE for Android's own media code, which
 * tests/line_client_check.py builds from the LINE XAPK: its key derivation
 * (@KEYS@), its verifying decryption stream (@STREAM@) and its 128 KiB
 * chunk digester (@DIGEST@). The template's @NAMES@ are replaced with the
 * classes found in that XAPK.
 *
 * Exits 0 when LINE's code accepts the video, its __ud-hash object and its
 * poster, and the message carries what LINE's apps expect; 1 otherwise; 2
 * when the harness itself is broken (an independent check disagrees with
 * LINE's code even on data it must accept or reject).
 */
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Base64;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

public final class LineVideoCheck {
	private static final List<String> failures = new ArrayList<>();

	private static void check(boolean ok, String what)
	{
		System.out.println((ok ? "ok    " : "FAIL  ") + what);
		if (!ok)
			failures.add(what);
	}

	private static void broken(String what)
	{
		System.out.println("HARNESS " + what);
		System.exit(2);
	}

	/* RFC 5869 HKDF-SHA256, written independently of LINE's code. */
	private static byte[] hkdf(byte[] ikm, byte[] info, int length)
		throws Exception
	{
		Mac mac = Mac.getInstance("HmacSHA256");

		mac.init(new SecretKeySpec(new byte[32], "HmacSHA256"));
		byte[] prk = mac.doFinal(ikm);
		byte[] okm = new byte[length], block = new byte[0];

		mac.init(new SecretKeySpec(prk, "HmacSHA256"));
		for (int at = 0, i = 1; at < length; i++) {
			mac.update(block);
			mac.update(info);
			mac.update((byte)i);
			block = mac.doFinal();
			int n = Math.min(block.length, length - at);

			System.arraycopy(block, 0, okm, at, n);
			at += n;
		}
		return okm;
	}

	private static byte[] chunkDigests(byte[] cipher, int length)
		throws Exception
	{
		ByteArrayOutputStream out = new ByteArrayOutputStream();

		for (int at = 0; at < length; at += 131072) {
			MessageDigest sha = MessageDigest.getInstance("SHA-256");

			sha.update(cipher, at, Math.min(131072, length - at));
			out.write(sha.digest());
		}
		return out.toByteArray();
	}

	/* Feeds LINE's stream as the network would, in 8 KiB pieces. */
	private static byte[] lineDecrypt(@KEYS@ keys, byte[] object,
					  @DIGEST@ digester) throws Exception
	{
		ByteArrayOutputStream plain = new ByteArrayOutputStream();
		@STREAM@ stream =
			new @STREAM@(plain, keys, object.length, digester);

		for (int at = 0; at < object.length; at += 8192)
			stream.write(object, at,
				     Math.min(8192, object.length - at));
		return plain.toByteArray();
	}

	private static boolean lineAccepts(@KEYS@ keys, byte[] object,
					   boolean chunked)
	{
		try {
			lineDecrypt(keys, object, chunked ? new @DIGEST@() : null);
			return true;
		} catch (@ERROR@ e) {
			return false;
		} catch (Exception e) {
			broken("LINE's stream failed unexpectedly: " + e);
			return false;
		}
	}

	private static String field(String json, String key)
	{
		Matcher m = Pattern.compile("\"" + Pattern.quote(key) +
					    "\"\\s*:\\s*(\"([^\"]*)\"|([0-9]+|null|true|false))")
				    .matcher(json);

		return !m.find() ? null : m.group(2) != null ? m.group(2) :
							     m.group(3);
	}

	public static void main(String[] args) throws Exception
	{
		Path dir = Path.of(args[0]);
		byte[] material = Base64.getDecoder().decode(
			Files.readString(dir.resolve("key")).trim());
		byte[] video = Files.readAllBytes(dir.resolve("video"));
		byte[] plain = Files.readAllBytes(dir.resolve("plain.mp4"));
		String meta = Files.readString(dir.resolve("meta.json"));
		Path hashPath = dir.resolve("hash"), previewPath = dir.resolve("preview");

		/* LINE's own key derivation, cross-checked. */
		@KEYS@ keys = @FACTORY@.a(0, 2 | 4 | 8, material, null, null);
		byte[] okm = hkdf(material,
				  "FileEncryption".getBytes(StandardCharsets.UTF_8),
				  76);

		if (keys == null || !Arrays.equals(keys.a, Arrays.copyOfRange(okm, 0, 32)) ||
		    !Arrays.equals(keys.b, Arrays.copyOfRange(okm, 32, 64)) ||
		    !Arrays.equals(Arrays.copyOfRange(keys.c, 0, 12),
				   Arrays.copyOfRange(okm, 64, 76)))
			broken("LINE's key derivation disagrees with RFC 5869");

		/* The video, through LINE's verifying stream, chunk by chunk. */
		@DIGEST@ digester = new @DIGEST@();
		byte[] opened = null;

		try {
			opened = lineDecrypt(keys, video, digester);
		} catch (@ERROR@ e) {
			opened = null;
		}
		check(opened != null,
		      "LINE's stream accepts the video's chunked HMAC tag");
		check(opened != null && Arrays.equals(opened, plain),
		      "LINE decrypts the video to the MP4 that was sent");
		byte[] expected = chunkDigests(video, video.length - 32);

		if (opened != null && !Arrays.equals(digester.a, expected))
			broken("LINE's chunk digester disagrees with SHA-256 per 128 KiB");
		check(Files.exists(hashPath) &&
			      Arrays.equals(Files.readAllBytes(hashPath), expected),
		      "the __ud-hash object holds LINE's 128 KiB chunk digests");

		/* Controls: LINE must reject these, or the harness proves nothing. */
		byte[] flipped = video.clone();

		flipped[flipped.length / 2] ^= 1;
		if (lineAccepts(keys, flipped, true))
			broken("LINE's stream accepted a flipped ciphertext byte");
		if (lineAccepts(keys, video, false))
			broken("LINE's stream accepted a chunked tag as a whole-file tag");

		/* The poster: a whole-file tag under the same key. */
		byte[] poster = null;

		if (Files.exists(previewPath)) {
			try {
				poster = lineDecrypt(keys, Files.readAllBytes(previewPath),
						     null);
			} catch (@ERROR@ e) {
				poster = null;
			}
		}
		check(poster != null && poster.length > 4 &&
			      (poster[0] & 0xff) == 0xff && (poster[1] & 0xff) == 0xd8 &&
			      (poster[poster.length - 2] & 0xff) == 0xff &&
			      (poster[poster.length - 1] & 0xff) == 0xd9,
		      "LINE decrypts the __ud-preview poster to a JPEG");

		/* The message, as LINE's apps expect a video (LINEJS #291). */
		check("2".equals(field(meta, "contentType")),
		      "content type 2 (video)");
		check("emv".equals(field(meta, "SID")), "SID emv");
		check(String.valueOf(video.length - 32).equals(field(meta, "FILE_SIZE")),
		      "FILE_SIZE is the ciphertext without its tag");
		String duration = field(meta, "DURATION");

		check(duration != null && Long.parseLong(duration) > 0,
		      "DURATION in milliseconds");
		check("2".equals(field(meta, "e2eeVersion")), "e2eeVersion 2");
		check("2".equals(field(meta, "e2eeMark")), "e2eeMark 2");
		check(field(meta, "MEDIA_CONTENT_INFO") == null,
		      "no MEDIA_CONTENT_INFO");
		check("video/mp4".equals(field(meta, "mime")),
		      "the video goes to OBS as video/mp4");
		System.out.println(failures.isEmpty() ?
					   "PASS  LINE 26.19 would open this video" :
					   "FAIL  " + failures.size() + " check(s)");
		System.exit(failures.isEmpty() ? 0 : 1);
	}
}
