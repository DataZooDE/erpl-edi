#!/usr/bin/env python3
"""Regenerate the generated XAdES vectors (ADR 0009 decision 16).

    python3 -I test/data/xades/gen_vectors.py        # from the repository root; needs xmlsec1 (1.3) and openssl

Writes policy/*.xml and positive/xmlsec-*-{pss,sha384,sha512,f2}.xml. Signed vectors are made by xmlsec1 from
templates built here, so their cryptographic validity is independent of erpl_edi; the rest are textual mutants of
committed signed vectors. The oracles (scripts/oracle_xades.sh) then decide `crypto_valid`; `profile_accepted` and
`reason` are assigned by hand in expected.tsv from ADR 0009 decision 13/14.
The DSS vectors (positive/dss-*.xml, attacks/dss-*) are signed by EU DSS 6.3 and the .NET ones by the KSeF C#
client's SignatureService (README); they are inputs here, not outputs.
"""
import base64, hashlib, pathlib, re, subprocess, sys, tempfile

HERE = pathlib.Path(__file__).resolve().parent
KEYS = HERE / "keys"
POS = HERE / "positive"
POL = HERE / "policy"

DS = "http://www.w3.org/2000/09/xmldsig#"
XADES = "http://uri.etsi.org/01903/v1.3.2#"
F2 = "http://www.w3.org/2002/06/xmldsig-filter2"
EXC = "http://www.w3.org/2001/10/xml-exc-c14n#"
ENV = "http://www.w3.org/2000/09/xmldsig#enveloped-signature"
SHA256 = "http://www.w3.org/2001/04/xmlenc#sha256"
SHA384 = "http://www.w3.org/2001/04/xmldsig-more#sha384"
SHA512 = "http://www.w3.org/2001/04/xmlenc#sha512"
SHA1 = "http://www.w3.org/2000/09/xmldsig#sha1"
MD5 = "http://www.w3.org/2001/04/xmldsig-more#md5"
RSA256 = "http://www.w3.org/2001/04/xmldsig-more#rsa-sha256"
RSA512 = "http://www.w3.org/2001/04/xmldsig-more#rsa-sha512"
RSA1 = "http://www.w3.org/2000/09/xmldsig#rsa-sha1"
PSS256 = "http://www.w3.org/2007/05/xmldsig-more#sha256-rsa-MGF1"
EC256 = "http://www.w3.org/2001/04/xmldsig-more#ecdsa-sha256"
EC384 = "http://www.w3.org/2001/04/xmldsig-more#ecdsa-sha384"
EC512 = "http://www.w3.org/2001/04/xmldsig-more#ecdsa-sha512"

BODY = """<?xml version="1.0" encoding="utf-8"?>
<AuthTokenRequest xmlns="http://ksef.mf.gov.pl/auth/token/2.0">
  <Challenge{chal_attr}>20250604-CR-461EA5B000-537A6BA15D-D7</Challenge>
  <ContextIdentifier>
    <Nip>1111111111</Nip>{in_child}
  </ContextIdentifier>
  <SubjectIdentifierType>certificateSubject</SubjectIdentifierType>
{sig}</AuthTokenRequest>"""


def cert_der(name):
    pem = (KEYS / f"{name}.crt").read_text()
    b64 = "".join(l for l in pem.splitlines() if not l.startswith("-----"))
    return base64.b64decode(b64)


def certdigest(name):
    return base64.b64encode(hashlib.sha256(cert_der(name)).digest()).decode()


R1_ENV = f'<ds:Transform Algorithm="{ENV}"/><ds:Transform Algorithm="{EXC}"/>'


def f2(filter_="subtract", xpath="/descendant::ds:Signature", ns=F2, extra="", dsdecl=""):
    return (f'<ds:Transform Algorithm="{F2}"><dsig-filter2:XPath xmlns:dsig-filter2="{ns}"{dsdecl} '
            f'Filter="{filter_}">{xpath}</dsig-filter2:XPath>{extra}</ds:Transform><ds:Transform Algorithm="{EXC}"/>')


def signature(key="rsa", sm=RSA256, c14n=EXC, c14n_body="", r1_uri="", r1_tr=R1_ENV, r1_dm=SHA256, r1_extra="",
              r2_uri="#SignedProperties", r2_dm=SHA256, r2_tr=f'<ds:Transform Algorithm="{EXC}"/>', extra_refs="",
              cd_cert=None, sp_id="SignedProperties", target="#Signature", obj_extra="", qp_extra="", sp_extra="",
              keyinfo='<ds:X509Data/>', sig_id="Signature"):
    cd = certdigest(cd_cert or key)
    return (
        f'<ds:Signature xmlns:ds="{DS}" Id="{sig_id}"><ds:SignedInfo>'
        f'<ds:CanonicalizationMethod Algorithm="{c14n}">{c14n_body}</ds:CanonicalizationMethod>'
        f'<ds:SignatureMethod Algorithm="{sm}"/>'
        f'<ds:Reference URI="{r1_uri}"{r1_extra}><ds:Transforms>{r1_tr}</ds:Transforms>'
        f'<ds:DigestMethod Algorithm="{r1_dm}"/><ds:DigestValue/></ds:Reference>'
        f'<ds:Reference Type="http://uri.etsi.org/01903#SignedProperties" URI="{r2_uri}"><ds:Transforms>{r2_tr}'
        f'</ds:Transforms><ds:DigestMethod Algorithm="{r2_dm}"/><ds:DigestValue/></ds:Reference>{extra_refs}'
        f'</ds:SignedInfo><ds:SignatureValue/><ds:KeyInfo>{keyinfo}</ds:KeyInfo>'
        f'<ds:Object><xades:QualifyingProperties xmlns:xades="{XADES}" Target="{target}">'
        f'<xades:SignedProperties Id="{sp_id}"><xades:SignedSignatureProperties>'
        f'<xades:SigningTime>2026-12-16T14:00:00Z</xades:SigningTime><xades:SigningCertificate><xades:Cert>'
        f'<xades:CertDigest><ds:DigestMethod Algorithm="{SHA256}"/><ds:DigestValue>{cd}</ds:DigestValue>'
        f'</xades:CertDigest></xades:Cert></xades:SigningCertificate></xades:SignedSignatureProperties>{sp_extra}'
        f'</xades:SignedProperties>{qp_extra}</xades:QualifyingProperties>{obj_extra}</ds:Object></ds:Signature>')


def sign(name, tmpl, key="rsa", outdir=POL, extra_args=()):
    out = outdir / f"{name}.xml"
    with tempfile.TemporaryDirectory() as td:
        t = pathlib.Path(td) / "t.xml"
        t.write_text(tmpl, encoding="utf-8")
        cmd = ["xmlsec1", "--sign", "--lax-key-search", "--privkey-pem", f"{KEYS}/{key}.key,{KEYS}/{key}.crt",
               "--enabled-reference-uris", "empty,same-doc", "--id-attr:Id", f"{XADES}:SignedProperties",
               "--id-attr:Id", "http://ksef.mf.gov.pl/auth/token/2.0:Challenge", *extra_args, "--output", str(out), str(t)]
        r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"xmlsec1 could not sign {name}: {r.stderr.strip()}")
    return out


def doc(sig, chal_attr="", in_child=""):
    return BODY.format(sig=sig, chal_attr=chal_attr, in_child=in_child)


def main():
    POL.mkdir(exist_ok=True)
    # --- positives signed by xmlsec1 (algorithms and the DSS transform shape) ---
    sign("xmlsec-rsa-pss", doc(signature(sm=PSS256)), outdir=POS)
    sign("xmlsec-rsa-sha512", doc(signature(sm=RSA512, r1_dm=SHA512, r2_dm=SHA512)), outdir=POS)
    sign("xmlsec-p384-sha384", doc(signature("p384", sm=EC384, r1_dm=SHA384, r2_dm=SHA384)), "p384", outdir=POS)
    sign("xmlsec-p521-sha512", doc(signature("p521", sm=EC512, r1_dm=SHA512, r2_dm=SHA512)), "p521", outdir=POS)
    sign("xmlsec-f2-rsa", doc(signature(r1_tr=f2())), outdir=POS)

    # --- decision 14, algorithms ---
    sign("sha1-digest", doc(signature(r1_dm=SHA1)))
    sign("rsa-sha1", doc(signature(sm=RSA1)))
    sign("rsa1024", doc(signature("rsa1024")), "rsa1024")
    sign("p192", doc(signature("p192", sm=EC256)), "p192")
    # --- transforms and canonicalisation ---
    xp = (f'<ds:Transform Algorithm="http://www.w3.org/TR/1999/REC-xpath-19991116"><ds:XPath>'
          f'not(ancestor-or-self::ds:Signature)</ds:XPath></ds:Transform><ds:Transform Algorithm="{EXC}"/>')
    sign("xpath-transform", doc(signature(r1_tr=xp)))
    xslt = ('<ds:Transform Algorithm="http://www.w3.org/TR/1999/REC-xslt-19991116">'
            '<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">'
            '<xsl:template match="/"><x/></xsl:template></xsl:stylesheet></ds:Transform>'
            f'<ds:Transform Algorithm="{EXC}"/>')
    sign("xslt-transform", doc(signature(r1_tr=xslt)))
    sign("c14n11", doc(signature(c14n="http://www.w3.org/2006/12/xml-c14n11")))
    sign("c14n-incl-comments", doc(signature(c14n="http://www.w3.org/TR/2001/REC-xml-c14n-20010315#WithComments")))
    sign("prefixlist-c14n", doc(signature(
        c14n_body=f'<ec:InclusiveNamespaces xmlns:ec="{EXC}" PrefixList="ds"/>')))
    sign("prefixlist-transform", doc(signature(
        r1_tr=f'<ds:Transform Algorithm="{ENV}"/><ds:Transform Algorithm="{EXC}"><ec:InclusiveNamespaces '
              f'xmlns:ec="{EXC}" PrefixList="#default"/></ds:Transform>')))
    sign("exc-comments-transform", doc(signature(
        r1_tr=f'<ds:Transform Algorithm="{ENV}"/><ds:Transform Algorithm="{EXC}WithComments"/>')))
    sign("r1-no-exc", doc(signature(r1_tr=f'<ds:Transform Algorithm="{ENV}"/>')))
    # --- XPath-Filter2 (DSS shape) variants ---
    sign("f2-intersect", doc(signature(r1_tr=f2(filter_="intersect", xpath="/"))))
    sign("f2-other-xpath", doc(signature(r1_tr=f2(xpath="/descendant::ds:Signature | /descendant::*[local-name()='Nip']"))))
    sign("f2-extra-child", doc(signature(r1_tr=f2(extra=f'<dsig-filter2:XPath xmlns:dsig-filter2="{F2}" '
                                                       f'Filter="union">/</dsig-filter2:XPath>'))))
    sign("f2-ds-rebound", doc(signature(r1_tr=f2(dsdecl=' xmlns:ds="http://example.org/not-dsig"'))))
    # --- references ---
    sign("r1-uri-fragment", doc(signature(r1_uri="#c1", r1_tr=f'<ds:Transform Algorithm="{EXC}"/>'),
                                chal_attr=' Id="c1"'))
    sign("r1-type", doc(signature(r1_extra=' Type="http://www.w3.org/2000/09/xmldsig#Object"')))
    sign("r2-not-signedprops", doc(signature(r2_uri="#c1"), chal_attr=' Id="c1"'))
    sign("three-references", doc(signature(extra_refs=(
        f'<ds:Reference URI="#c1"><ds:Transforms><ds:Transform Algorithm="{EXC}"/></ds:Transforms>'
        f'<ds:DigestMethod Algorithm="{SHA256}"/><ds:DigestValue/></ds:Reference>')), chal_attr=' Id="c1"'))
    # --- Ids ---
    sign("dup-ID", doc(signature(), chal_attr=' ID="SignedProperties"'))
    sign("dup-lower-id", doc(signature(), chal_attr=' id="Signature"'))
    sign("dup-unreferenced", doc(signature(), chal_attr=' Id="c1"', in_child='<Extra Id="c1"/>'))
    # --- the QualifyingProperties tree ---
    sign("second-qualifyingprops", doc(signature(obj_extra=(
        f'<xades:QualifyingProperties xmlns:xades="{XADES}" Target="#Signature"><xades:SignedProperties Id="sp2">'
        f'<xades:SignedSignatureProperties><xades:SigningTime>2020-01-01T00:00:00Z</xades:SigningTime>'
        f'</xades:SignedSignatureProperties></xades:SignedProperties></xades:QualifyingProperties>'))))
    sign("second-signedprops", doc(signature(qp_extra=(
        '<xades:SignedProperties Id="sp2"><xades:SignedSignatureProperties><xades:SigningTime>'
        '2020-01-01T00:00:00Z</xades:SigningTime></xades:SignedSignatureProperties></xades:SignedProperties>'))))
    sign("qp-target-mismatch", doc(signature(target="#Other")))
    sign("signing-certificate-missing", doc(signature().replace(
        re.search(r"<xades:SigningCertificate>.*</xades:SigningCertificate>", signature()).group(0), "")))
    # --- KeyInfo and the signer certificate ---
    sign("certdigest-no-match", doc(signature(cd_cert="ec")))
    # --- placement ---
    inner = signature()
    sign("sig-in-child", doc("", in_child="\n    " + inner))
    env = (f'<?xml version="1.0" encoding="utf-8"?>\n' + signature(r1_uri="#data", r1_tr=f'<ds:Transform Algorithm="{EXC}"/>',
           obj_extra='').replace('</ds:Signature>', '<ds:Object Id="data"><AuthTokenRequest xmlns="http://ksef.mf.gov.pl/auth/'
                                 'token/2.0"><Challenge>20250604-CR-461EA5B000-537A6BA15D-D7</Challenge></AuthTokenRequest>'
                                 '</ds:Object></ds:Signature>'))
    sign("enveloping", env)

    # --- textual mutants of committed signed vectors (oracles decide crypto validity) ---
    xr = (POS / "xmlsec-rsa.xml").read_text(encoding="utf-8")
    dss = (POS / "dss-rsa.xml").read_text(encoding="utf-8")
    dn = (POS / "dotnet-rsa.xml").read_text(encoding="utf-8")
    sigtext = re.search(r"<ds:Signature .*</ds:Signature>", xr, re.S).group(0)
    m = {}
    m["two-signatures"] = xr.replace("</AuthTokenRequest>", sigtext.replace('Id="Signature"', 'Id="Signature2"').replace(
        'Id="SignedProperties"', 'Id="SignedProperties2"').replace('URI="#SignedProperties"', 'URI="#SignedProperties2"')
        .replace('Target="#Signature"', 'Target="#Signature2"') + "</AuthTokenRequest>")
    dsig = re.search(r"<ds:Signature .*</ds:Signature>", dss, re.S).group(0)
    m["two-signatures-dss"] = dss.replace("</AuthTokenRequest>", re.sub(r'(Id|URI|Target)="(#?)([^"]+)"',
        r'\1="\2\3-2"', dsig) + "</AuthTokenRequest>")
    # KeyInfo is not signed: these edits leave the signature intact for the oracles
    m["retrieval-method"] = xr.replace("<ds:KeyInfo>", '<ds:KeyInfo><ds:RetrievalMethod URI="http://127.0.0.1:9/k.cer" '
                                       'Type="http://www.w3.org/2000/09/xmldsig#rawX509Certificate"/>', 1)
    cert = re.search(r"<ds:X509Certificate>.*?</ds:X509Certificate>", xr, re.S).group(0)
    m["certdigest-two-match"] = xr.replace(cert, cert + cert, 1)
    m["keyinfo-other-cert"] = xr.replace(cert, "<ds:X509Certificate>" + base64.b64encode(cert_der("rsa-b")).decode()
                                         + "</ds:X509Certificate>", 1)
    many = "".join("<ds:X509Certificate>" + base64.b64encode(cert_der("rsa-b")).decode() + "</ds:X509Certificate>"
                   for _ in range(10))
    m["eleven-certificates"] = xr.replace(cert, cert + many, 1)
    m["keyinfo-unknown-attr"] = xr.replace("<ds:KeyInfo>", '<ds:KeyInfo foo="bar">', 1)
    m["keyinfo-text"] = xr.replace("<ds:X509Data>", "<ds:X509Data>text", 1)
    m["keyinfo-keyvalue"] = xr.replace("<ds:KeyInfo>", "<ds:KeyInfo><ds:KeyName>k</ds:KeyName>", 1)
    m["comment-in-signedinfo"] = xr.replace("<ds:SignedInfo>", "<ds:SignedInfo><!--c-->", 1)
    m["doctype"] = xr.replace("<AuthTokenRequest", "<!DOCTYPE AuthTokenRequest>\n<AuthTokenRequest", 1)
    m["entity-ref"] = xr.replace("<Nip>1111111111</Nip>", "<Nip>&nip;</Nip>", 1)
    m["dup-attribute"] = xr.replace("<Nip>", '<Nip a="1" a="1">', 1)
    # xmlsec1 refuses MD5 and an unknown filter namespace, and registers xml:id itself (duplicates abort it):
    # these three are textual mutants (MD5 and the filter namespace break SignedInfo; KeyInfo is unsigned)
    m["md5-digest"] = xr.replace(f'<ds:DigestMethod Algorithm="{SHA256}"/>', f'<ds:DigestMethod Algorithm="{MD5}"/>', 1)
    xf2 = (POS / "xmlsec-f2-rsa.xml").read_text(encoding="utf-8")
    m["f2-other-ns"] = xf2.replace(f'xmlns:dsig-filter2="{F2}"', f'xmlns:dsig-filter2="{F2}#other"', 1)
    m["dup-xml-id"] = xr.replace("<ds:KeyInfo>", '<ds:KeyInfo xml:id="SignedProperties">', 1)
    m["no-signature"] = (HERE / "src" / "auth.xml").read_text(encoding="utf-8")
    m["r2-unresolved"] = xr.replace('URI="#SignedProperties"', 'URI="#nowhere"', 1)
    m["sigvalue-der-ecdsa"] = None  # filled below
    m["comment-split-dotnet"] = dn.replace("<Nip>1111111111</Nip>", "<Nip>11111<!-- 99999 -->11111</Nip>", 1)
    m["pi-in-content"] = xr.replace("<Nip>1111111111</Nip>", "<Nip>1111111111<?pi x?></Nip>", 1)
    m["cdata-in-content"] = xr.replace("<Nip>1111111111</Nip>", "<Nip><![CDATA[1111111111]]></Nip>", 1)
    m["crlf-in-content"] = xr.replace("\n", "\r\n")
    # ECDSA SignatureValue in DER instead of R||S
    xe = (POS / "xmlsec-ec.xml").read_text(encoding="utf-8")
    sv = re.search(r"<ds:SignatureValue>(.*?)</ds:SignatureValue>", xe, re.S).group(1)
    raw = base64.b64decode("".join(sv.split()))
    def der_int(b):
        b = b.lstrip(b"\0") or b"\0"
        if b[0] & 0x80:
            b = b"\0" + b
        return b"\x02" + bytes([len(b)]) + b
    body = der_int(raw[:32]) + der_int(raw[32:])
    m["sigvalue-der-ecdsa"] = xe.replace(sv, base64.b64encode(b"\x30" + bytes([len(body)]) + body).decode(), 1)
    for k, v in m.items():
        (POL / f"{k}.xml").write_text(v, encoding="utf-8", newline="")
    # UTF-16 copy of a valid vector (decision 13: input must be UTF-8)
    (POL / "utf16.xml").write_bytes(xr.replace('encoding="UTF-8"', 'encoding="UTF-16"').encode("utf-16"))


if __name__ == "__main__":
    main()
