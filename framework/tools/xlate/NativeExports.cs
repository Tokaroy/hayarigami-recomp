using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

public static unsafe class NativeExports
{
    // UTF-8 NUL-terminated service envelope {job:{...},out:...}; output overrides envelope.out.
    // Caller owns all buffers. Keys stay within one output directory. Return 0/-1, with optional error text.
    [UnmanagedCallersOnly(EntryPoint = "xlate_translate_json")]
    public static int Translate(byte* request, byte* output, byte* error, int capacity)
    {
        string failure;
        try
        {
            if (request == null || output == null) throw new ArgumentNullException("request/output");
            string root = Marshal.PtrToStringUTF8((nint)output);
            if (string.IsNullOrWhiteSpace(root)) throw new ArgumentException("output directory is required");
            var envelope = JsonNode.Parse(Marshal.PtrToStringUTF8((nint)request)).AsObject();
            var job = envelope["job"]?.AsObject() ?? throw new ArgumentException("job is required");
            string key = job["key"]?.GetValue<string>();
            if (string.IsNullOrEmpty(key)) throw new ArgumentException("key is required");
            foreach (char c in key)
                if (!char.IsAsciiLetterOrDigit(c) && c != '_' && c != '-') throw new ArgumentException("key must contain only ASCII letters, digits, underscore or hyphen");
            Directory.CreateDirectory(root);
            failure = SwshXlate.Translate(job, root);
        }
        catch (Exception e) { failure = e.GetType().Name + ": " + e.Message; }
        if (error != null && capacity > 0)
        {
            byte[] bytes = Encoding.UTF8.GetBytes(failure ?? "");
            int count = Math.Min(bytes.Length, capacity - 1);
            bytes.AsSpan(0, count).CopyTo(new Span<byte>(error, count));
            error[count] = 0;
        }
        return failure == null ? 0 : -1;
    }

    // The build embeds SHA-256(source inputs, target); no runtime path or sidecar is consulted.
    [UnmanagedCallersOnly(EntryPoint = "xlate_identity_hex")]
    public static int Identity(byte* output, int capacity)
    {
        if (output == null || capacity < 65) return -1;
        for (int i = 0; i < 64; ++i) output[i] = (byte)TranslatorIdentity.Hex[i];
        output[64] = 0;
        return 0;
    }
}
