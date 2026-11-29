/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * sd_phonon: a Speech Dispatcher output module for Gradium's Phonon engine.
 *
 * Speech is generated in-process by libptts_ffi.so, the same patched runtime the Phonon add-on
 * loads, and handed back to the server; the module opens no audio device. ptts_speak calls back
 * on the thread that called it, so the module speaks synchronously: each callback passes its
 * audio to the server and reads the server's pending commands, which is how STOP arrives.
 *
 * Index marks are honoured by speaking the text between marks as separate requests and
 * reporting each mark after the audio before it, in the same stream.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <sonic.h>
#include <speech-dispatcher/spd_module_main.h>

#include "ptts.h"
#include "voices.h"

#define SAMPLE_RATE 24000
/* phononNVDA's MAX_INPUT; requests are split at a space below this many bytes. */
#define REQUEST_BYTES 4096
#define MAX_BREAK_MS 10000
#define PCM16_MAX 32767
/* NVDA's leading-silence threshold, 1/1024 of full scale. */
#define SILENCE_PEAK (PCM16_MAX / 1024)
#define VOICE_COUNT (sizeof(builtInVoices) / sizeof(builtInVoices[0]))
#define FALLBACK_VOICE "Freya"

typedef struct {
	char *data;
	size_t length, capacity;
} Buffer;

static PttsHandle *engine;
static sonicStream sonic;
static SPDVoice **speechdVoices;
static bool *voiceInstalled;
static char modelPath[PATH_MAX];
static bool useGpu = true;
static bool haveAdapter;
static uint8_t gpuAdapter[16];
static float temperature = 0.3f; /* phononNVDA's Default voice variation */
static char backend[256] = "CPU";

static volatile int stopRequested;
static volatile int pauseRequested;
static int speaking;
static bool leading; /* true until the first audible sample of a message */
static bool checkDecoderStart;
static FILE *debugFile;

static struct {
	int rate, pitch, volume;
	SPDVoiceType voiceType;
	SPDSpelling spelling;
	char *language;
	char *voice;
} settings = { 0, 0, 0, SPD_FEMALE1, SPD_SPELL_OFF, NULL, NULL };

static void debug(const char *format, ...)
{
	va_list args;

	if (!debugFile)
		return;
	va_start(args, format);
	fputs("phonon: ", debugFile);
	vfprintf(debugFile, format, args);
	fputc('\n', debugFile);
	fflush(debugFile);
	va_end(args);
}

static char *copy(const char *text)
{
	return text ? strdup(text) : NULL;
}

/* --- Engine ------------------------------------------------------------------------------- */

static bool is_model(const char *dir)
{
	char path[PATH_MAX];
	struct stat info;

	if (!dir || !*dir || snprintf(path, sizeof(path), "%s/model.safetensors", dir) >= (int)sizeof(path))
		return false;
	if (stat(path, &info) != 0 || !S_ISREG(info.st_mode))
		return false;
	snprintf(path, sizeof(path), "%s/config.json", dir);
	return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

/* PhononModel in phonon.conf, then $PHONON_MODEL, then the XDG data directories. */
static bool find_model(void)
{
	const char *home = getenv("HOME");
	const char *dataHome = getenv("XDG_DATA_HOME");
	const char *dataDirs = getenv("XDG_DATA_DIRS");
	char candidate[PATH_MAX];

	if (*modelPath)
		return is_model(modelPath);
	if (is_model(getenv("PHONON_MODEL"))) {
		snprintf(modelPath, sizeof(modelPath), "%s", getenv("PHONON_MODEL"));
		return true;
	}
	if (dataHome && *dataHome)
		snprintf(candidate, sizeof(candidate), "%s/phonon", dataHome);
	else if (home)
		snprintf(candidate, sizeof(candidate), "%s/.local/share/phonon", home);
	else
		candidate[0] = 0;
	if (is_model(candidate)) {
		snprintf(modelPath, sizeof(modelPath), "%s", candidate);
		return true;
	}
	if (!dataDirs || !*dataDirs)
		dataDirs = "/usr/local/share:/usr/share";
	while (*dataDirs) {
		size_t length = strcspn(dataDirs, ":");

		if (length && length < sizeof(candidate) - 8) {
			snprintf(candidate, sizeof(candidate), "%.*s/phonon", (int)length, dataDirs);
			if (is_model(candidate)) {
				snprintf(modelPath, sizeof(modelPath), "%s", candidate);
				return true;
			}
		}
		dataDirs += length;
		if (*dataDirs == ':')
			dataDirs++;
	}
	return false;
}

static const char *engine_error(void)
{
	const char *detail = ptts_last_error(engine);

	return detail && *detail ? detail : "unknown native engine error";
}

static bool count_samples(const float *pcm, size_t count, void *user)
{
	(void)pcm;
	*(size_t *)user += count;
	return true;
}

/* As the add-on does: a Vulkan handle is used only after it has spoken. */
static bool open_gpu(void)
{
	PttsResult result;
	size_t samples = 0;
	const char *name;

	engine = ptts_new_vulkan(modelPath, "en", haveAdapter ? gpuAdapter : NULL);
	if (!engine) {
		fprintf(stderr, "Phonon GPU unavailable; using CPU: %s\n", engine_error());
		return false;
	}
	if (!ptts_speak(engine, "A", count_samples, &samples, &result) || !samples) {
		fprintf(stderr, "Phonon GPU synthesis unavailable; using CPU: %s\n",
			samples ? engine_error() : "no audio");
		ptts_free(engine);
		engine = NULL;
		return false;
	}
	name = ptts_vulkan_name(engine);
	snprintf(backend, sizeof(backend), "GPU (Vulkan): %s", name && *name ? name : "unnamed adapter");
	return true;
}

static bool open_engine(void)
{
	if (useGpu && open_gpu())
		return true;
	engine = ptts_new(modelPath, PTTS_UNIT_CPU, "en");
	if (!engine)
		return false;
	snprintf(backend, sizeof(backend), useGpu ? "CPU fallback" : "CPU");
	return true;
}

/* Only the catalogue voices the model folder actually has are offered. */
static int build_voice_list(void)
{
	const char *names = ptts_voices(engine);
	size_t offered = 0, i;

	voiceInstalled = calloc(VOICE_COUNT, sizeof(*voiceInstalled));
	speechdVoices = calloc(VOICE_COUNT + 1, sizeof(*speechdVoices));
	if (!voiceInstalled || !speechdVoices)
		return -1;
	for (const char *name = names; name && *name; name += strlen(name) + 1)
		for (i = 0; i < VOICE_COUNT; i++)
			if (!strcmp(name, builtInVoices[i].name))
				voiceInstalled[i] = true;
	for (i = 0; i < VOICE_COUNT; i++) {
		SPDVoice *voice;

		if (!voiceInstalled[i])
			continue;
		voice = calloc(1, sizeof(*voice));
		if (!voice)
			return -1;
		voice->name = copy(builtInVoices[i].name);
		voice->language = copy(builtInVoices[i].language);
		voice->variant = copy(builtInVoices[i].female < 0 ? "character"
			: builtInVoices[i].female ? "female" : "male");
		speechdVoices[offered++] = voice;
		if (!voice->name || !voice->language || !voice->variant)
			return -1;
	}
	return offered ? 0 : -1;
}

static void free_voice_list(void)
{
	if (speechdVoices) {
		for (SPDVoice **voice = speechdVoices; *voice; voice++) {
			free((*voice)->name);
			free((*voice)->language);
			free((*voice)->variant);
			free(*voice);
		}
	}
	free(speechdVoices);
	speechdVoices = NULL;
	free(voiceInstalled);
	voiceInstalled = NULL;
}

/* --- Voice and language selection -------------------------------------------------------- */

static bool engine_language(const char *tag, char out[3])
{
	static const char *const supported[] = { "en", "fr", "de", "es", "pt" };

	if (!tag || strlen(tag) < 2 || (tag[2] && tag[2] != '-' && tag[2] != '_'))
		return false;
	for (size_t i = 0; i < sizeof(supported) / sizeof(*supported); i++)
		if (!strncasecmp(tag, supported[i], 2)) {
			memcpy(out, supported[i], 3);
			return true;
		}
	return false;
}

static bool same_language(const char *a, const char *b, bool withRegion)
{
	size_t i;

	for (i = 0; a[i] && b[i]; i++) {
		char x = a[i] == '_' ? '-' : a[i], y = b[i] == '_' ? '-' : b[i];

		if (!withRegion && x == '-' && y == '-')
			return true;
		if (tolower((unsigned char)x) != tolower((unsigned char)y))
			return false;
	}
	if (!withRegion)
		return (!a[i] || a[i] == '-' || a[i] == '_') && (!b[i] || b[i] == '-' || b[i] == '_');
	return !a[i] && !b[i];
}

/* male1..3 and child_male pick the first, second or third male voice; likewise for female. */
static int pick_by_type(const char *language, bool withRegion)
{
	int female = (settings.voiceType >= SPD_FEMALE1 && settings.voiceType <= SPD_FEMALE3)
		|| settings.voiceType == SPD_CHILD_FEMALE;
	int wanted = settings.voiceType >= SPD_FEMALE1 && settings.voiceType <= SPD_FEMALE3
		? settings.voiceType - SPD_FEMALE1
		: settings.voiceType >= SPD_MALE1 && settings.voiceType <= SPD_MALE3
		? settings.voiceType - SPD_MALE1 : 0;
	int first = -1, firstOfGender = -1, seen = 0;

	for (size_t i = 0; i < VOICE_COUNT; i++) {
		const PhononVoice *voice = &builtInVoices[i];

		if (!voiceInstalled[i] || voice->female < 0 || !same_language(voice->language, language, withRegion))
			continue;
		if (first < 0)
			first = (int)i;
		if (voice->female != female)
			continue;
		if (firstOfGender < 0)
			firstOfGender = (int)i;
		if (seen++ == wanted)
			return (int)i;
	}
	return firstOfGender >= 0 ? firstOfGender : first;
}

static int find_voice(const char *name)
{
	for (size_t i = 0; name && i < VOICE_COUNT; i++)
		if (voiceInstalled[i] && !strcasecmp(builtInVoices[i].name, name))
			return (int)i;
	return -1;
}

/* The voice and normalization language for the next request. */
static const char *choose_voice(char language[3])
{
	const char *requested = settings.language && strcmp(settings.language, "NULL") ? settings.language : NULL;
	int index = find_voice(settings.voice);

	if (index < 0 && requested) {
		index = pick_by_type(requested, true);
		if (index < 0)
			index = pick_by_type(requested, false);
	}
	if (index < 0)
		index = find_voice(FALLBACK_VOICE);
	if (index < 0)
		index = pick_by_type("en", false);
	if (!engine_language(requested, language)
		&& (index < 0 || !engine_language(builtInVoices[index].language, language)))
		memcpy(language, "en", 3);
	return index >= 0 ? builtInVoices[index].name : NULL;
}

/* --- Audio --------------------------------------------------------------------------------- */

static void send_audio(short *samples, int count)
{
	AudioTrack track = {
		.bits = 16, .num_channels = 1, .sample_rate = SAMPLE_RATE,
		.num_samples = count, .samples = samples,
	};

	if (count > 0 && !stopRequested)
		module_tts_output_server(&track, SPD_AUDIO_LE);
}

static void drain_sonic(void)
{
	short out[4096];
	int count;

	while ((count = sonicReadShortFromStream(sonic, out, (int)(sizeof(out) / sizeof(*out)))) > 0)
		send_audio(out, count);
}

/* The bundled decoder emits this waveform before speech; see phononNVDA's _audio.py. */
static const struct { int index, sample; } decoderStart[] = {
	{ 0, -35 }, { 2, -66 }, { 4, -170 }, { 10, -244 }, { 21, -192 },
	{ 32, 70 }, { 49, 66 }, { 64, 84 }, { 80, 2 }, { 110, -16 },
};

static size_t decoder_start_length(const float *pcm, size_t count)
{
	const size_t scan = SAMPLE_RATE * 20 / 1000, needQuiet = SAMPLE_RATE * 5 / 1000;
	size_t quiet = 0;

	if (count <= (size_t)decoderStart[sizeof(decoderStart) / sizeof(*decoderStart) - 1].index)
		return 0;
	for (size_t i = 0; i < sizeof(decoderStart) / sizeof(*decoderStart); i++)
		if (fabsf(pcm[decoderStart[i].index] * PCM16_MAX - decoderStart[i].sample) > 16)
			return 0;
	/* Remove the pulse only when a quiet run separates it from speech. */
	for (size_t i = 0; i < count && i < scan; i++) {
		float peak = fabsf(pcm[i] * PCM16_MAX);

		if (peak > 512)
			return 0;
		quiet = peak <= SILENCE_PEAK ? quiet + 1 : 0;
		if (quiet == needQuiet)
			return i + 1 - quiet;
	}
	return 0;
}

static bool on_audio(const float *pcm, size_t count, void *user)
{
	(void)user;
	if (stopRequested)
		return false;
	if (checkDecoderStart) {
		size_t skip = decoder_start_length(pcm, count);

		checkDecoderStart = false;
		pcm += skip;
		count -= skip;
	}
	/* A message starts at its first audible sample, as NVDA's leading-silence trim does. */
	while (leading && count && fabsf(*pcm * PCM16_MAX) <= SILENCE_PEAK) {
		pcm++;
		count--;
	}
	if (count) {
		leading = false;
		while (count) {
			int part = count > INT_MAX ? INT_MAX : (int)count;

			sonicWriteFloatToStream(sonic, (float *)pcm, part);
			pcm += part;
			count -= (size_t)part;
		}
		drain_sonic();
	}
	module_process(STDIN_FILENO, 0);
	return !stopRequested;
}

static void send_silence(int milliseconds)
{
	short zeros[SAMPLE_RATE / 100];
	long remaining = (long)SAMPLE_RATE * milliseconds / 1000;

	if (leading)
		return;
	memset(zeros, 0, sizeof(zeros));
	sonicFlushStream(sonic);
	drain_sonic();
	while (remaining > 0 && !stopRequested) {
		int part = remaining > (long)(sizeof(zeros) / sizeof(*zeros)) ? (int)(sizeof(zeros) / sizeof(*zeros)) : (int)remaining;

		send_audio(zeros, part);
		remaining -= part;
		module_process(STDIN_FILENO, 0);
	}
}

/* phononNVDA's rate curve without Rate boost: half speed to triple speed. */
static void configure_sonic(void)
{
	float position = settings.rate / 100.0f;
	float volume = settings.volume <= 0 ? (settings.volume + 100) / 100.0f : 1 + settings.volume / 200.0f;

	sonicSetSpeed(sonic, powf(position > 0 ? 3 : 2, position));
	sonicSetPitch(sonic, powf(2, settings.pitch / 200.0f));
	sonicSetVolume(sonic, volume);
}

/* --- Text ---------------------------------------------------------------------------------- */

static int buffer_append(Buffer *buffer, const char *text, size_t length)
{
	if (buffer->length + length + 1 > buffer->capacity) {
		size_t capacity = buffer->capacity ? buffer->capacity : 256;
		char *data;

		while (capacity < buffer->length + length + 1)
			capacity *= 2;
		data = realloc(buffer->data, capacity);
		if (!data)
			return -1;
		buffer->data = data;
		buffer->capacity = capacity;
	}
	memcpy(buffer->data + buffer->length, text, length);
	buffer->length += length;
	buffer->data[buffer->length] = 0;
	return 0;
}

static int append_codepoint(Buffer *buffer, unsigned long code)
{
	char out[4];
	size_t length;

	if (!code || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
		code = ' ';
	if (code < 0x80) {
		out[0] = (char)code;
		length = 1;
	} else if (code < 0x800) {
		out[0] = (char)(0xC0 | code >> 6);
		out[1] = (char)(0x80 | (code & 0x3F));
		length = 2;
	} else if (code < 0x10000) {
		out[0] = (char)(0xE0 | code >> 12);
		out[1] = (char)(0x80 | (code >> 6 & 0x3F));
		out[2] = (char)(0x80 | (code & 0x3F));
		length = 3;
	} else {
		out[0] = (char)(0xF0 | code >> 18);
		out[1] = (char)(0x80 | (code >> 12 & 0x3F));
		out[2] = (char)(0x80 | (code >> 6 & 0x3F));
		out[3] = (char)(0x80 | (code & 0x3F));
		length = 4;
	}
	return buffer_append(buffer, out, length);
}

/* Decode one entity at text, which starts with '&'. Returns the bytes consumed. */
static size_t append_entity(Buffer *buffer, const char *text)
{
	static const struct { const char *name; char value; } named[] = {
		{ "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' }, { "&apos;", '\'' },
	};
	const char *end = strchr(text, ';');

	for (size_t i = 0; i < sizeof(named) / sizeof(*named); i++)
		if (!strncmp(text, named[i].name, strlen(named[i].name)))
			return buffer_append(buffer, &named[i].value, 1) ? 0 : strlen(named[i].name);
	if (text[1] == '#' && end && end - text <= 10) {
		char *stop;
		unsigned long code = text[2] == 'x' || text[2] == 'X'
			? strtoul(text + 3, &stop, 16) : strtoul(text + 2, &stop, 10);

		if (stop == end)
			return append_codepoint(buffer, code) ? 0 : (size_t)(end - text + 1);
	}
	return buffer_append(buffer, "&", 1) ? 0 : 1;
}

/* The value of attribute name in the tag [tag, end), copied, or NULL. */
static char *attribute(const char *tag, const char *end, const char *name)
{
	size_t length = strlen(name);

	for (const char *at = tag; at + length < end; at++) {
		const char *value;
		char quote;
		const char *close;

		if (strncmp(at, name, length) || !isspace((unsigned char)at[-1]))
			continue;
		value = at + length;
		while (value < end && isspace((unsigned char)*value))
			value++;
		if (value >= end || *value != '=')
			continue;
		value++;
		while (value < end && isspace((unsigned char)*value))
			value++;
		if (value >= end || (*value != '"' && *value != '\''))
			continue;
		quote = *value++;
		close = memchr(value, quote, (size_t)(end - value));
		return close ? strndup(value, (size_t)(close - value)) : NULL;
	}
	return NULL;
}

static bool tag_is(const char *tag, const char *name)
{
	size_t length = strlen(name);

	return !strncmp(tag + 1, name, length) && (isspace((unsigned char)tag[1 + length])
		|| tag[1 + length] == '/' || tag[1 + length] == '>');
}

static int break_milliseconds(const char *value)
{
	char *unit;
	double amount = value ? strtod(value, &unit) : 0;

	if (!value || unit == value || !(amount >= 0))
		return 0;
	if (!strcmp(unit, "s"))
		amount *= 1000;
	else if (strcmp(unit, "ms"))
		return 0;
	return amount > MAX_BREAK_MS ? MAX_BREAK_MS : (int)amount;
}

/* Split a request at a space before REQUEST_BYTES bytes, never inside a UTF-8 sequence. */
static size_t request_length(const char *text, size_t length)
{
	size_t cut;

	if (length <= REQUEST_BYTES)
		return length;
	for (cut = REQUEST_BYTES; cut > REQUEST_BYTES / 2; cut--)
		if (text[cut] == ' ')
			return cut;
	for (cut = REQUEST_BYTES; cut && ((unsigned char)text[cut] & 0xC0) == 0x80; cut--)
		;
	return cut;
}

static bool blank(const char *text, size_t length)
{
	for (size_t i = 0; i < length; i++)
		if (!isspace((unsigned char)text[i]))
			return false;
	return true;
}

static int speak_text(Buffer *buffer)
{
	char language[3];
	const char *voice;
	const char *text = buffer->data;
	size_t length = buffer->length;

	if (!length || blank(text, length)) {
		buffer->length = 0;
		return 0;
	}
	voice = choose_voice(language);
	if ((voice && !ptts_set_voice(engine, voice)) || !ptts_set_language(engine, language)) {
		fprintf(stderr, "Phonon could not select voice or language: %s\n", engine_error());
		return -1;
	}
	while (length && !stopRequested) {
		size_t part = request_length(text, length);
		char saved = text[part];
		PttsResult result;
		bool spoke;

		((char *)text)[part] = 0;
		debug("speaking %zu bytes as %s (%s)", part, voice ? voice : "default", language);
		checkDecoderStart = leading;
		spoke = blank(text, part) || ptts_speak(engine, text, on_audio, NULL, &result);
		((char *)text)[part] = saved;
		if (!spoke && !stopRequested) {
			fprintf(stderr, "Phonon could not generate this utterance: %s\n", engine_error());
			return -1;
		}
		text += part;
		length -= part;
		while (length && *text == ' ') {
			text++;
			length--;
		}
	}
	sonicFlushStream(sonic);
	drain_sonic();
	buffer->length = 0;
	return 0;
}

static int append_spelled(Buffer *buffer, const char *text, size_t length)
{
	for (size_t i = 0; i < length;) {
		size_t width = 1;

		while (i + width < length && ((unsigned char)text[i + width] & 0xC0) == 0x80)
			width++;
		if (!isspace((unsigned char)text[i])
			&& (buffer_append(buffer, text + i, width) || buffer_append(buffer, " ", 1)))
			return -1;
		i += width;
	}
	return 0;
}

/* Speak speechd's SSML: text, entities, <mark name>, <break time>; other tags are dropped. */
static int speak_ssml(const char *text, bool spell)
{
	Buffer buffer = { 0 }, plain = { 0 };
	int status = 0;

	for (const char *at = text; *at && !stopRequested && !status;) {
		if (*at == '<') {
			const char *end = strchr(at, '>');

			if (!end)
				break;
			if (tag_is(at, "mark") || tag_is(at, "break")) {
				bool mark = tag_is(at, "mark");
				char *value = attribute(at, end, mark ? "name" : "time");

				if (spell && plain.length)
					status = append_spelled(&buffer, plain.data, plain.length);
				plain.length = 0;
				if (!status)
					status = speak_text(&buffer);
				if (!status && mark && value && !stopRequested)
					module_report_index_mark(value);
				else if (!status && !mark)
					send_silence(break_milliseconds(value));
				free(value);
			} else if (buffer_append(&plain, " ", 1)) {
				status = -1;
			}
			at = end + 1;
		} else if (*at == '&') {
			size_t used = append_entity(&plain, at);

			if (!used)
				status = -1;
			at += used ? used : 1;
		} else {
			size_t run = strcspn(at, "<&");

			status = buffer_append(&plain, at, run);
			at += run;
		}
		if (!spell && plain.length && !status) {
			status = buffer_append(&buffer, plain.data, plain.length);
			plain.length = 0;
		}
	}
	if (!status && spell && plain.length)
		status = append_spelled(&buffer, plain.data, plain.length);
	if (!status && !stopRequested)
		status = speak_text(&buffer);
	free(buffer.data);
	free(plain.data);
	return status;
}

/* A KEY message names a key, e.g. "a", "space" or "shift_a"; speak the name readably. */
static int speak_key(const char *text)
{
	char *copy_ = strdup(text);
	int status;

	if (!copy_)
		return -1;
	for (char *at = copy_; *at; at++)
		if (*at == '_')
			*at = ' ';
	status = speak_ssml(copy_, false);
	free(copy_);
	return status;
}

/* --- Speech Dispatcher interface ---------------------------------------------------------- */

static int parse_bool(const char *value, bool *out)
{
	if (!strcmp(value, "1") || !strcasecmp(value, "yes") || !strcasecmp(value, "true"))
		*out = true;
	else if (!strcmp(value, "0") || !strcasecmp(value, "no") || !strcasecmp(value, "false"))
		*out = false;
	else
		return -1;
	return 0;
}

static int parse_int(const char *value, int minimum, int maximum, int *out)
{
	char *end;
	long parsed;

	errno = 0;
	parsed = strtol(value, &end, 10);
	if (errno || end == value || *end || parsed < minimum || parsed > maximum)
		return -1;
	*out = (int)parsed;
	return 0;
}

static int parse_adapter(const char *value)
{
	if (!*value || !strcasecmp(value, "auto")) {
		haveAdapter = false;
		return 0;
	}
	if (strlen(value) != 32)
		return -1;
	for (int i = 0; i < 16; i++) {
		char byte[3] = { value[2 * i], value[2 * i + 1], 0 };
		char *end;

		if (!isxdigit((unsigned char)byte[0]) || !isxdigit((unsigned char)byte[1]))
			return -1;
		gpuAdapter[i] = (uint8_t)strtoul(byte, &end, 16);
	}
	haveAdapter = true;
	return 0;
}

int module_config(const char *configFile)
{
	FILE *file;
	char line[PATH_MAX + 64];
	int number = 0;

	if (!configFile || !*configFile)
		return 0;
	file = fopen(configFile, "r");
	if (!file)
		return 0; /* No file: every setting keeps its default. */
	while (fgets(line, sizeof(line), file)) {
		char *key = line, *value;
		int bad = 0;

		number++;
		while (isspace((unsigned char)*key))
			key++;
		if (!*key || *key == '#')
			continue;
		value = key + strcspn(key, " \t\r\n");
		if (*value)
			*value++ = 0;
		while (isspace((unsigned char)*value))
			value++;
		value[strcspn(value, "\r\n")] = 0;
		for (size_t end = strlen(value); end && isspace((unsigned char)value[end - 1]); end--)
			value[end - 1] = 0;
		if (strlen(value) >= 2 && value[0] == '"' && value[strlen(value) - 1] == '"') {
			value[strlen(value) - 1] = 0;
			value++;
		}
		if (!strcasecmp(key, "PhononModel")) {
			bad = snprintf(modelPath, sizeof(modelPath), "%s", value) >= (int)sizeof(modelPath);
		} else if (!strcasecmp(key, "PhononUseGPU")) {
			bad = parse_bool(value, &useGpu);
		} else if (!strcasecmp(key, "PhononGPUAdapter")) {
			bad = parse_adapter(value);
		} else if (!strcasecmp(key, "PhononVoiceVariation")) {
			char *end;
			float parsed = strtof(value, &end);

			bad = end == value || *end || !(parsed >= 0 && parsed <= 2);
			if (!bad)
				temperature = parsed;
		} else if (!strcasecmp(key, "Debug")) {
			bool enabled;

			bad = parse_bool(value, &enabled);
		} else {
			fprintf(stderr, "Phonon: %s:%d: unknown setting %s is ignored\n", configFile, number, key);
		}
		if (bad) {
			fprintf(stderr, "Phonon: %s:%d: invalid value for %s\n", configFile, number, key);
			fclose(file);
			return -1;
		}
	}
	fclose(file);
	return 0;
}

int module_init(char **statusInfo)
{
	module_audio_set_server();
	if (!find_model()) {
		*statusInfo = copy("Phonon could not find its model; set PhononModel in phonon.conf");
		return -1;
	}
	if (!open_engine()) {
		char message[PATH_MAX + 600];

		snprintf(message, sizeof(message), "Phonon could not load its model from %s: %s",
			modelPath, engine_error());
		*statusInfo = copy(message);
		return -1;
	}
	if (temperature >= 0 && !ptts_set_temperature(engine, temperature))
		fprintf(stderr, "Phonon could not set voice variation: %s\n", engine_error());
	sonic = sonicCreateStream(SAMPLE_RATE, 1);
	if (!sonic || build_voice_list() != 0) {
		*statusInfo = copy("Phonon found no usable voices in its model folder");
		return -1;
	}
	{
		char message[PATH_MAX + 320];

		snprintf(message, sizeof(message), "Phonon initialized from %s using %s", modelPath, backend);
		*statusInfo = copy(message);
	}
	debug("initialized: %s", backend);
	return 0;
}

SPDVoice **module_list_voices(void)
{
	return speechdVoices;
}

void module_speak_sync(const char *data, size_t bytes, SPDMessageType messageType)
{
	char *message;
	int status;

	if (speaking || !engine || bytes == SIZE_MAX || !(message = malloc(bytes + 1))) {
		module_speak_error();
		return;
	}
	memcpy(message, data, bytes);
	message[bytes] = 0;
	speaking = 1;
	stopRequested = 0;
	pauseRequested = 0;
	leading = true;
	module_speak_ok();
	module_report_event_begin();
	configure_sonic();
	switch (messageType) {
	case SPD_MSGTYPE_SOUND_ICON:
		status = 0; /* Phonon has no sound icons; the server plays its own. */
		break;
	case SPD_MSGTYPE_KEY:
		status = speak_key(message);
		break;
	case SPD_MSGTYPE_CHAR:
		status = speak_ssml(message, false);
		break;
	case SPD_MSGTYPE_SPELL:
		status = speak_ssml(message, true);
		break;
	default:
		status = speak_ssml(message, settings.spelling == SPD_SPELL_ON);
		break;
	}
	free(message);
	/* Discard anything Sonic still holds for a message that was stopped. */
	sonicFlushStream(sonic);
	if (stopRequested) {
		short discard[1024];

		while (sonicReadShortFromStream(sonic, discard, 1024) > 0)
			;
	}
	drain_sonic();
	speaking = 0;
	if (pauseRequested)
		module_report_event_pause();
	else if (stopRequested || status)
		module_report_event_stop();
	else
		module_report_event_end();
}

int module_stop(void)
{
	stopRequested = 1;
	return 0;
}

size_t module_pause(void)
{
	pauseRequested = 1;
	stopRequested = 1;
	return 0;
}

int module_close(void)
{
	if (engine) {
		ptts_free(engine);
		engine = NULL;
	}
	if (sonic) {
		sonicDestroyStream(sonic);
		sonic = NULL;
	}
	free_voice_list();
	free(settings.language);
	settings.language = NULL;
	free(settings.voice);
	settings.voice = NULL;
	if (debugFile) {
		fclose(debugFile);
		debugFile = NULL;
	}
	return 0;
}

static int set_string(char **field, const char *value)
{
	char *value_ = strcmp(value, "NULL") ? copy(value) : NULL;

	if (strcmp(value, "NULL") && !value_)
		return -1;
	free(*field);
	*field = value_;
	return 0;
}

int module_set(const char *variable, const char *value)
{
	static const char *const voiceTypes[] = {
		"male1", "male2", "male3", "female1", "female2", "female3", "child_male", "child_female",
	};

	if (!strcmp(variable, "rate"))
		return parse_int(value, -100, 100, &settings.rate);
	if (!strcmp(variable, "pitch"))
		return parse_int(value, -100, 100, &settings.pitch);
	if (!strcmp(variable, "volume"))
		return parse_int(value, -100, 100, &settings.volume);
	if (!strcmp(variable, "pitch_range") || !strcmp(variable, "punctuation_mode")
		|| !strcmp(variable, "cap_let_recogn"))
		return 0; /* Accepted; Phonon has no control for these. */
	if (!strcmp(variable, "spelling_mode")) {
		if (!strcmp(value, "on"))
			settings.spelling = SPD_SPELL_ON;
		else if (!strcmp(value, "off"))
			settings.spelling = SPD_SPELL_OFF;
		else
			return -1;
		return 0;
	}
	if (!strcmp(variable, "voice")) {
		for (int i = 0; i < 8; i++)
			if (!strcmp(value, voiceTypes[i])) {
				settings.voiceType = (SPDVoiceType)(SPD_MALE1 + i);
				return 0;
			}
		return -1;
	}
	if (!strcmp(variable, "language"))
		return set_string(&settings.language, value);
	if (!strcmp(variable, "synthesis_voice"))
		return set_string(&settings.voice, value);
	return -1;
}

int module_audio_set(const char *variable, const char *value)
{
	return !strcmp(variable, "audio_output_method") && !strcmp(value, "server") ? 0 : -1;
}

int module_audio_init(char **statusInfo)
{
	(void)statusInfo;
	return 0;
}

int module_loglevel_set(const char *variable, const char *value)
{
	int level;

	return strcmp(variable, "log_level") ? -1 : parse_int(value, 0, 5, &level);
}

int module_debug(int enable, const char *filename)
{
	FILE *file = NULL;

	if (enable) {
		if (!filename || !(file = fopen(filename, "w")))
			return -1;
	}
	if (debugFile)
		fclose(debugFile);
	debugFile = file;
	return 0;
}

int module_loop(void)
{
	return module_process(STDIN_FILENO, 1);
}
