// Cryptographic release verification: Ed25519 SHA256SUMS signature checks and
// Sigstore SLSA build attestation verification against Fulcio/GitHub Actions OIDC.
module;

#include <openssl/asn1.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

module gale.core;

import std;
import nlohmann.json;

namespace gale {

namespace {

using json = nlohmann::json;

#if defined(__has_embed)
#  if __has_embed("attest_root.json")
#    define LR_HAS_ATTEST_ROOT 1
#  endif
#endif
#ifdef LR_HAS_ATTEST_ROOT
#  if defined(__clang__)
#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wc23-extensions"
#  endif
constexpr unsigned char kEmbeddedAttestRoot[] = {
#embed "attest_root.json"
};
#  if defined(__clang__)
#    pragma clang diagnostic pop
#  endif
std::string_view embeddedAttestRootJson() {
    return {reinterpret_cast<const char *>(kEmbeddedAttestRoot), sizeof(kEmbeddedAttestRoot)};
}
#else
std::string_view embeddedAttestRootJson() { return {}; }
#endif

std::expected<std::vector<unsigned char>, std::string> decodeBase64Strict(std::string_view input) {
    std::string clean;
    clean.reserve(input.size());
    for (char ch : input) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        clean.push_back(ch);
    }
    if (clean.empty() || (clean.size() % 4) != 0) {
        return std::unexpected("invalid base64 length");
    }
    std::size_t padding = 0;
    if (!clean.empty() && clean.back() == '=') {
        ++padding;
        if (clean.size() >= 2 && clean[clean.size() - 2] == '=') {
            ++padding;
        }
    }
    std::vector<unsigned char> out((clean.size() / 4) * 3);
    const int decoded = EVP_DecodeBlock(
        out.data(), reinterpret_cast<const unsigned char *>(clean.data()),
        static_cast<int>(clean.size()));
    if (decoded < 0) {
        return std::unexpected("invalid base64 encoding");
    }
    const std::size_t actual = static_cast<std::size_t>(decoded) - padding;
    out.resize(actual);
    return out;
}

std::string extractFulcioExtensionString(X509 *cert, const char *oid_dotted) {
    if (cert == nullptr) {
        return {};
    }
    std::unique_ptr<ASN1_OBJECT, decltype(&ASN1_OBJECT_free)> obj{
        OBJ_txt2obj(oid_dotted, 1), ASN1_OBJECT_free};
    if (!obj) {
        return {};
    }
    const int idx = X509_get_ext_by_OBJ(cert, obj.get(), -1);
    if (idx < 0) {
        return {};
    }
    X509_EXTENSION *ext = X509_get_ext(cert, idx);
    if (ext == nullptr) {
        return {};
    }
    ASN1_OCTET_STRING *oct = X509_EXTENSION_get_data(ext);
    if (oct == nullptr || ASN1_STRING_length(oct) <= 0) {
        return {};
    }
    const unsigned char *data = ASN1_STRING_get0_data(oct);
    const int len = ASN1_STRING_length(oct);
    // Fulcio v2 extensions (1.3.6.1.4.1.57264.1.8+) wrap a DER UTF8String;
    // Fulcio v1 extensions (1.3.6.1.4.1.57264.1.1) store raw UTF-8 bytes.
    if (len >= 2 && data[0] == 0x0c) {
        const unsigned char *p = data;
        std::unique_ptr<ASN1_UTF8STRING, decltype(&ASN1_UTF8STRING_free)> utf8{
            d2i_ASN1_UTF8STRING(nullptr, &p, len), ASN1_UTF8STRING_free};
        if (utf8 && ASN1_STRING_get0_data(utf8.get()) != nullptr) {
            return {reinterpret_cast<const char *>(ASN1_STRING_get0_data(utf8.get())),
                    static_cast<std::size_t>(ASN1_STRING_length(utf8.get()))};
        }
    }
    return {reinterpret_cast<const char *>(data), static_cast<std::size_t>(len)};
}

std::vector<std::string> extractSanUris(X509 *cert) {
    std::vector<std::string> uris;
    if (cert == nullptr) {
        return uris;
    }
    std::unique_ptr<GENERAL_NAMES, decltype(&GENERAL_NAMES_free)> names{
        static_cast<GENERAL_NAMES *>(X509_get_ext_d2i(cert, NID_subject_alt_name, nullptr, nullptr)),
        GENERAL_NAMES_free};
    if (!names) {
        return uris;
    }
    const int count = sk_GENERAL_NAME_num(names.get());
    for (int i = 0; i < count; ++i) {
        const GENERAL_NAME *entry = sk_GENERAL_NAME_value(names.get(), i);
        if (entry != nullptr && entry->type == GEN_URI && entry->d.uniformResourceIdentifier != nullptr) {
            const unsigned char *ptr = ASN1_STRING_get0_data(entry->d.uniformResourceIdentifier);
            const int len = ASN1_STRING_length(entry->d.uniformResourceIdentifier);
            if (ptr != nullptr && len > 0) {
                uris.emplace_back(reinterpret_cast<const char *>(ptr), static_cast<std::size_t>(len));
            }
        }
    }
    return uris;
}

std::string regexEscape(std::string_view input) {
    std::string out;
    out.reserve(input.size() * 2);
    for (char ch : input) {
        switch (ch) {
        case '.': case '^': case '$': case '|': case '(': case ')':
        case '[': case ']': case '{': case '}': case '*': case '+': case '?': case '\\':
            out.push_back('\\');
            [[fallthrough]];
        default:
            out.push_back(ch);
        }
    }
    return out;
}

std::expected<void, std::string> verifySingleAttestationBundle(
    const json &bundle,
    std::string_view expected_sha256_hex,
    std::string_view expected_repo,
    std::string_view trusted_root_json) {
    if (!bundle.is_object()) {
        return std::unexpected("attestation bundle is not a JSON object");
    }

    // 1. Extract leaf certificate DER bytes.
    std::string cert_b64;
    if (const auto vm = bundle.find("verificationMaterial"); vm != bundle.end() && vm->is_object()) {
        if (const auto cert = vm->find("certificate"); cert != vm->end() && cert->is_object()) {
            if (const auto rb = cert->find("rawBytes"); rb != cert->end() && rb->is_string()) {
                cert_b64 = rb->get<std::string>();
            }
        }
        if (cert_b64.empty()) {
            if (const auto chain = vm->find("x509CertificateChain");
                chain != vm->end() && chain->is_object()) {
                if (const auto certs = chain->find("certificates");
                    certs != chain->end() && certs->is_array() && !certs->empty() &&
                    (*certs)[0].is_object()) {
                    if (const auto rb = (*certs)[0].find("rawBytes");
                        rb != (*certs)[0].end() && rb->is_string()) {
                        cert_b64 = rb->get<std::string>();
                    }
                }
            }
        }
    }
    if (cert_b64.empty()) {
        return std::unexpected("attestation bundle missing signing certificate");
    }
    auto cert_der = decodeBase64Strict(cert_b64);
    if (!cert_der) {
        return std::unexpected("attestation certificate base64 decode failed");
    }
    const unsigned char *leaf_ptr = cert_der->data();
    std::unique_ptr<X509, decltype(&X509_free)> leaf{
        d2i_X509(nullptr, &leaf_ptr, static_cast<long>(cert_der->size())), X509_free};
    if (!leaf) {
        return std::unexpected("attestation certificate X.509 parse failed");
    }

    // 2. Build X509_STORE from trusted root (supports single JSON or NDJSON).
    const std::string_view root_src =
        trusted_root_json.empty() ? embeddedAttestRootJson() : trusted_root_json;
    if (root_src.empty()) {
        return std::unexpected("no Sigstore trusted root available");
    }

    struct X509StackDeleter {
        void operator()(STACK_OF(X509) *s) const { sk_X509_free(s); }
    };
    std::unique_ptr<X509_STORE, decltype(&X509_STORE_free)> store{X509_STORE_new(), X509_STORE_free};
    std::unique_ptr<STACK_OF(X509), X509StackDeleter> intermediates{sk_X509_new_null()};
    std::vector<std::unique_ptr<X509, decltype(&X509_free)>> owned_intermediates;
    if (!store || !intermediates) {
        return std::unexpected("cannot allocate OpenSSL X509_STORE");
    }
    // Fulcio certificates are short-lived (10 min); validity is bound to signing time.
    X509_STORE_set_flags(store.get(), X509_V_FLAG_NO_CHECK_TIME);

    int loaded_roots = 0;
    auto loadRootDoc = [&](const json &doc) {
        const auto cas = doc.find("certificateAuthorities");
        if (cas == doc.end() || !cas->is_array()) {
            return;
        }
        for (const auto &ca : *cas) {
            if (!ca.is_object()) continue;
            const auto cc = ca.find("certChain");
            if (cc == ca.end() || !cc->is_object()) continue;
            const auto certs = cc->find("certificates");
            if (certs == cc->end() || !certs->is_array()) continue;
            for (const auto &c : *certs) {
                if (!c.is_object()) continue;
                const auto rb = c.find("rawBytes");
                if (rb == c.end() || !rb->is_string()) continue;
                auto der = decodeBase64Strict(rb->get<std::string>());
                if (!der) continue;
                const unsigned char *p = der->data();
                std::unique_ptr<X509, decltype(&X509_free)> x{
                    d2i_X509(nullptr, &p, static_cast<long>(der->size())), X509_free};
                if (!x) continue;
                if (X509_check_issued(x.get(), x.get()) == X509_V_OK) {
                    if (X509_STORE_add_cert(store.get(), x.get()) == 1) {
                        ++loaded_roots;
                    }
                } else {
                    sk_X509_push(intermediates.get(), x.get());
                    owned_intermediates.push_back(std::move(x));
                }
            }
        }
    };

    const json whole = json::parse(root_src, nullptr, false);
    if (!whole.is_discarded() && whole.is_object()) {
        loadRootDoc(whole);
    } else {
        std::size_t pos = 0;
        while (pos < root_src.size()) {
            const std::size_t nl = root_src.find('\n', pos);
            const std::string_view line =
                nl == std::string_view::npos ? root_src.substr(pos) : root_src.substr(pos, nl - pos);
            if (!trim(line).empty()) {
                const json item = json::parse(line, nullptr, false);
                if (!item.is_discarded() && item.is_object()) {
                    loadRootDoc(item);
                }
            }
            if (nl == std::string_view::npos) break;
            pos = nl + 1;
        }
    }
    if (loaded_roots == 0) {
        return std::unexpected("Sigstore trusted root contained no root CA certificates");
    }

    std::unique_ptr<X509_STORE_CTX, decltype(&X509_STORE_CTX_free)> sctx{
        X509_STORE_CTX_new(), X509_STORE_CTX_free};
    if (!sctx || X509_STORE_CTX_init(sctx.get(), store.get(), leaf.get(), intermediates.get()) != 1) {
        return std::unexpected("cannot initialize X.509 verification context");
    }
    if (X509_verify_cert(sctx.get()) != 1) {
        const int err = X509_STORE_CTX_get_error(sctx.get());
        return std::unexpected(
            std::format("attestation certificate chain verification failed: {}",
                        X509_verify_cert_error_string(err)));
    }

    // 3. Verify Fulcio OIDC issuer & GitHub Actions workflow SAN identity.
    std::string issuer = extractFulcioExtensionString(leaf.get(), "1.3.6.1.4.1.57264.1.8");
    if (issuer.empty()) {
        issuer = extractFulcioExtensionString(leaf.get(), "1.3.6.1.4.1.57264.1.1");
    }
    if (issuer != "https://token.actions.githubusercontent.com") {
        return std::unexpected(
            std::format("attestation OIDC issuer mismatch: got \"{}\"", issuer));
    }

    const std::string src_repo = extractFulcioExtensionString(leaf.get(), "1.3.6.1.4.1.57264.1.12");
    const std::string expected_repo_uri = std::format("https://github.com/{}", expected_repo);
    if (!src_repo.empty() && src_repo != expected_repo_uri) {
        return std::unexpected(
            std::format("attestation source repository mismatch: got \"{}\"", src_repo));
    }

    const std::regex san_pattern(
        std::format("^https://github\\.com/{}/\\.github/workflows/release\\.yml@refs/(heads/main|tags/v[0-9A-Za-z.+-]+)$",
                    regexEscape(expected_repo)));
    const auto uris = extractSanUris(leaf.get());
    bool san_matched = false;
    for (const auto &uri : uris) {
        if (std::regex_match(uri, san_pattern)) {
            san_matched = true;
            break;
        }
    }
    if (!san_matched) {
        return std::unexpected("attestation certificate SAN did not match release.yml workflow");
    }

    // 4. Verify DSSE envelope signature using leaf public key.
    const auto dsse = bundle.find("dsseEnvelope");
    if (dsse == bundle.end() || !dsse->is_object()) {
        return std::unexpected("attestation bundle missing dsseEnvelope");
    }
    const auto pt_it = dsse->find("payloadType");
    const auto pl_it = dsse->find("payload");
    const auto sigs_it = dsse->find("signatures");
    if (pt_it == dsse->end() || !pt_it->is_string() || pl_it == dsse->end() || !pl_it->is_string() ||
        sigs_it == dsse->end() || !sigs_it->is_array() || sigs_it->empty()) {
        return std::unexpected("attestation dsseEnvelope is incomplete");
    }
    const std::string payload_type = pt_it->get<std::string>();
    auto payload_bytes = decodeBase64Strict(pl_it->get<std::string>());
    if (!payload_bytes) {
        return std::unexpected("attestation DSSE payload base64 decode failed");
    }
    const std::string pae = std::format(
        "DSSEv1 {} {} {} ", payload_type.size(), payload_type, payload_bytes->size()) +
        std::string(reinterpret_cast<const char *>(payload_bytes->data()), payload_bytes->size());

    EVP_PKEY *leaf_key = X509_get0_pubkey(leaf.get());
    if (leaf_key == nullptr) {
        return std::unexpected("attestation certificate has no public key");
    }
    const int key_id = EVP_PKEY_base_id(leaf_key);
    const EVP_MD *md_alg = (key_id == EVP_PKEY_ED25519 || key_id == EVP_PKEY_ED448) ? nullptr : EVP_sha256();

    bool dsse_sig_ok = false;
    for (const auto &sig_entry : *sigs_it) {
        if (!sig_entry.is_object()) continue;
        const auto s_it = sig_entry.find("sig");
        if (s_it == sig_entry.end() || !s_it->is_string()) continue;
        auto sig_bytes = decodeBase64Strict(s_it->get<std::string>());
        if (!sig_bytes) continue;
        std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> vctx{
            EVP_MD_CTX_new(), EVP_MD_CTX_free};
        if (!vctx) continue;
        if (EVP_DigestVerifyInit(vctx.get(), nullptr, md_alg, nullptr, leaf_key) == 1 &&
            EVP_DigestVerify(vctx.get(), sig_bytes->data(), sig_bytes->size(),
                             reinterpret_cast<const unsigned char *>(pae.data()), pae.size()) == 1) {
            dsse_sig_ok = true;
            break;
        }
    }
    if (!dsse_sig_ok) {
        return std::unexpected("attestation DSSE signature verification failed");
    }

    // 5. Verify in-toto statement subject digest matches expected SHA-256.
    const std::string_view payload_view{
        reinterpret_cast<const char *>(payload_bytes->data()), payload_bytes->size()};
    const json stmt = json::parse(payload_view, nullptr, false);
    if (stmt.is_discarded() || !stmt.is_object()) {
        return std::unexpected("attestation DSSE payload is not valid JSON");
    }
    const auto type_it = stmt.find("_type");
    if (type_it == stmt.end() || !type_it->is_string() ||
        !startsWith(type_it->get<std::string>(), "https://in-toto.io/Statement/")) {
        return std::unexpected("attestation payload is not an in-toto Statement");
    }
    const std::string want_hex = toLower(trim(expected_sha256_hex));
    const auto subj_it = stmt.find("subject");
    if (subj_it == stmt.end() || !subj_it->is_array()) {
        return std::unexpected("attestation statement has no subjects");
    }
    for (const auto &subj : *subj_it) {
        if (!subj.is_object()) continue;
        const auto dig_it = subj.find("digest");
        if (dig_it == subj.end() || !dig_it->is_object()) continue;
        const auto sha_it = dig_it->find("sha256");
        if (sha_it != dig_it->end() && sha_it->is_string() &&
            toLower(trim(sha_it->get<std::string>())) == want_hex) {
            return {};
        }
    }
    return std::unexpected("attestation statement does not cover the downloaded SHA-256 digest");
}

} // namespace

std::expected<void, std::string> verifyEd25519Signature(std::string_view message,
                                                        std::string_view signature_b64,
                                                        std::string_view public_key_b64) {
    auto pub = decodeBase64Strict(public_key_b64);
    if (!pub || pub->size() != 32) {
        return std::unexpected("invalid Ed25519 public key");
    }
    auto sig = decodeBase64Strict(signature_b64);
    if (!sig || sig->size() != 64) {
        return std::unexpected("invalid Ed25519 signature");
    }
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{
        EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pub->data(), pub->size()),
        EVP_PKEY_free};
    if (!key) {
        return std::unexpected("cannot load Ed25519 public key");
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{
        EVP_MD_CTX_new(), EVP_MD_CTX_free};
    if (!ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) != 1) {
        return std::unexpected("cannot initialize Ed25519 verifier");
    }
    if (EVP_DigestVerify(ctx.get(), sig->data(), sig->size(),
                         reinterpret_cast<const unsigned char *>(message.data()),
                         message.size()) != 1) {
        return std::unexpected("Ed25519 signature verification failed");
    }
    return {};
}

std::expected<void, std::string> verifyBuildAttestationBundle(
    std::string_view bundle_json,
    std::string_view expected_sha256_hex,
    std::string_view expected_repo,
    std::string_view trusted_root_json) {
    const json doc = json::parse(bundle_json, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        return std::unexpected("invalid attestation JSON");
    }
    if (const auto arr = doc.find("attestations"); arr != doc.end() && arr->is_array()) {
        if (arr->empty()) {
            return std::unexpected("no build attestations found for this artifact");
        }
        std::string last_err = "attestation verification failed";
        for (const auto &entry : *arr) {
            if (!entry.is_object()) continue;
            const auto b = entry.find("bundle");
            if (b == entry.end() || !b->is_object()) continue;
            if (auto res = verifySingleAttestationBundle(*b, expected_sha256_hex, expected_repo,
                                                         trusted_root_json)) {
                return {};
            } else {
                last_err = res.error();
            }
        }
        return std::unexpected(last_err);
    }
    return verifySingleAttestationBundle(doc, expected_sha256_hex, expected_repo, trusted_root_json);
}

} // namespace gale
