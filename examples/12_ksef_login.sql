-- 12: sign the KSeF login request, check the signature, and see what a changed request looks like.
--
-- You are a developer who connects a system to the Polish e-invoice service KSeF. To log in, you ask KSeF
-- for a challenge, build a login request (AuthTokenRequest) and sign it with your certificate (XAdES).
-- This example does the signing and the checking. It uses a throwaway test key from the repository,
-- never a real one, and it makes no network call: the challenge below is a fixed sample.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/12_ksef_login.sql
-- Prerequisite: erpl_edi loaded; the test key test/data/xades/keys/rsa.p12 (password 'test', for the NIP 1111111111).
-- checks: 7
-- Expected values are read by hand from the test certificate (openssl: serialNumber=TINPL-1111111111) and from the
-- request that is built; the reasons are the ones listed in docs/guides/03-errors.md.

-- Step 1. The key goes into a TEMPORARY secret, so the password is not stored on disk. The key stays inside the secret.
-- The password 'test' is written here only because this is a throwaway test key. With a real key, do not write the
-- password into a script (DuckDB's query log keeps statement text). Read it from a file into a variable instead:
--   SET VARIABLE pw = (SELECT trim(content) FROM read_text('path/to/password.txt'));
--   CREATE TEMPORARY SECRET ksef_seal (TYPE ksef, pkcs12_path 'path/to/seal.p12', password getvariable('pw'));
CREATE TEMPORARY SECRET ksef_seal (TYPE ksef, pkcs12_path 'test/data/xades/keys/rsa.p12', password 'test');

-- The secret exists. Only its name and type are shown, with a filter on our own secret.
SELECT name, type, persistent FROM duckdb_secrets() WHERE name = 'ksef_seal';

-- Step 2. The login request for a challenge and a company NIP. The challenge is what KSeF returned, 36 characters.
CREATE TABLE request AS
SELECT ksef_auth_request('20250604-CR-461EA5B000-537A6BA15D-D7', 'nip', '1111111111') AS xml;
SELECT xml FROM request;

-- Step 3. Sign it. The signing time is fixed here so that the example gives the same result every day;
-- without it, the start of the query is used.
CREATE TABLE signed AS
SELECT xades_sign(xml, secret := 'ksef_seal', signing_time := TIMESTAMPTZ '2026-12-17 10:00:00+00') AS xml
FROM request;
SELECT length(xml) AS signed_bytes, xml LIKE '%<ds:Signature%' AS has_signature FROM signed;

-- Step 4. Check the signature. Intact means the signature fits the document; it does not mean you trust the signer.
-- The signer's NIP comes from the certificate inside the document. No certificate chain and no revocation list is
-- checked here (KSeF does that), so do not authorize anyone on this NIP alone.
SELECT v.intact, v.reason, v.algorithm, v.signing_time, v.signer.nip
FROM (SELECT xades_verify(xml) AS v FROM signed);

-- Step 5. Somebody changes the NIP in the signed request. The signature no longer fits.
CREATE TABLE tampered AS
SELECT replace(xml, '<Nip>1111111111</Nip>', '<Nip>2222222222</Nip>') AS xml FROM signed;
SELECT v.intact, v.reason, v.detail, v.signer IS NULL AS signer_unknown
FROM (SELECT xades_verify(xml) AS v FROM tampered);

-- Step 6. Read values only from what the signature covers (signed_xml), and only when it is intact.
-- signed_xml is NULL when the signature is not intact, so a changed file cannot smuggle in 2222222222.
SELECT which, v.intact, CASE WHEN v.intact THEN regexp_extract(v.signed_xml, '<Nip>(\d+)</Nip>', 1) END AS nip_read
FROM (SELECT 'signed' AS which, xades_verify(xml) AS v FROM signed
      UNION ALL SELECT 'tampered', xades_verify(xml) FROM tampered) ORDER BY which DESC;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- step 1: the secret was created as a temporary ksef secret
SELECT CASE WHEN count(*) = 1 AND bool_and(type = 'ksef' AND NOT persistent)
            THEN 'PASS step 1: a temporary ksef secret exists' ELSE error('FAIL step 1: secret') END
FROM duckdb_secrets() WHERE name = 'ksef_seal';

-- step 2: Challenge 20250604-CR-461EA5B000-537A6BA15D-D7 is 36 characters (8+1+2+1+10+1+10+1+2 = 36 by hand), Nip 1111111111
SELECT CASE WHEN xml LIKE '%<Challenge>20250604-CR-461EA5B000-537A6BA15D-D7</Challenge>%'
                 AND xml LIKE '%<Nip>1111111111</Nip>%' AND xml LIKE '%<AuthTokenRequest %'
                 AND length('20250604-CR-461EA5B000-537A6BA15D-D7') = 36
            THEN 'PASS step 2: the request holds the challenge and the NIP' ELSE error('FAIL step 2: request') END
FROM request;

-- step 3: the signed text is the request plus a ds:Signature, so it is longer than the request
SELECT CASE WHEN s.xml LIKE '%<ds:Signature%' AND length(s.xml) > length(r.xml) AND s.xml LIKE '%<Nip>1111111111</Nip>%'
            THEN 'PASS step 3: the request carries a signature' ELSE error('FAIL step 3: signed') END
FROM signed s, request r;

-- step 4: signed with the given time 2026-12-17 10:00:00 UTC by a certificate with serialNumber=TINPL-1111111111
SELECT CASE WHEN v.intact AND v.reason = 'ok' AND v.signer.nip = '1111111111'
                 AND v.signing_time = '2026-12-17T10:00:00Z'
            THEN 'PASS step 4: intact, reason ok, signer NIP 1111111111, signing time as given' ELSE error('FAIL step 4: verify ' || v.reason) END
FROM (SELECT xades_verify(xml) AS v FROM signed);

-- step 5: the changed NIP changes the digest of the signed document, so the reason is digest_mismatch (03-errors.md)
SELECT CASE WHEN NOT v.intact AND v.reason = 'digest_mismatch' AND v.signer IS NULL
            THEN 'PASS step 5: a changed NIP is digest_mismatch and gives no signer' ELSE error('FAIL step 5: ' || v.reason) END
FROM (SELECT xades_verify(xml) AS v FROM tampered);

-- step 6: the intact file gives 1111111111; the tampered file gives nothing, not 2222222222
SELECT CASE WHEN list(which || '=' || coalesce(nip_read, 'NULL') ORDER BY which) = ['signed=1111111111', 'tampered=NULL']
            THEN 'PASS step 6: only the intact file gives a NIP' ELSE error('FAIL step 6') END
FROM (SELECT 'signed' AS which, CASE WHEN v.intact THEN regexp_extract(v.signed_xml, '<Nip>(\d+)</Nip>', 1) END AS nip_read
      FROM (SELECT xades_verify(xml) AS v FROM signed)
      UNION ALL
      SELECT 'tampered', CASE WHEN v.intact THEN regexp_extract(v.signed_xml, '<Nip>(\d+)</Nip>', 1) END
      FROM (SELECT xades_verify(xml) AS v FROM tampered));

-- the secret shows its password and pkcs12 as redacted (only our own secret is queried), and no line of the base64
-- body of the test private key appears in the signed XML (the key file is read, never printed)
SELECT CASE WHEN (SELECT secret_string FROM duckdb_secrets() WHERE name = 'ksef_seal') LIKE '%password=redacted%'
                 AND (SELECT secret_string FROM duckdb_secrets() WHERE name = 'ksef_seal') LIKE '%pkcs12_base64=redacted%'
                 AND (SELECT count(*) FROM (SELECT unnest(string_split(content, chr(10))) AS l FROM read_text('test/data/xades/keys/rsa.key'))
                      WHERE length(trim(l)) >= 20 AND l NOT LIKE '-----%') > 0
                 AND NOT EXISTS (SELECT 1 FROM (SELECT unnest(string_split(content, chr(10))) AS l FROM read_text('test/data/xades/keys/rsa.key')),
                                 signed WHERE length(trim(l)) >= 20 AND l NOT LIKE '-----%' AND contains(signed.xml, trim(l)))
            THEN 'PASS the secret is redacted and no private key line is in the signed request' ELSE error('FAIL key material') END;
