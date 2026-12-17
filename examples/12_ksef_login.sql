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
SELECT v.intact, v.reason, v.algorithm, v.signing_time, v.signer.nip
FROM (SELECT xades_verify(xml) AS v FROM signed);

-- Step 5. Somebody changes the NIP in the signed request. The signature no longer fits.
CREATE TABLE tampered AS
SELECT replace(xml, '<Nip>1111111111</Nip>', '<Nip>2222222222</Nip>') AS xml FROM signed;
SELECT v.intact, v.reason, v.detail, v.signer IS NULL AS signer_unknown
FROM (SELECT xades_verify(xml) AS v FROM tampered);

-- Step 6. Read values only from what the signature covers (signed_xml), never from the file around it.
SELECT regexp_extract(v.signed_xml, '<Nip>(\d+)</Nip>', 1) AS nip_in_signed_xml
FROM (SELECT xades_verify(xml) AS v FROM signed);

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

-- step 6: the signed text still says 1111111111; the tampered file says 2222222222 but is not intact
SELECT CASE WHEN regexp_extract(v.signed_xml, '<Nip>(\d+)</Nip>', 1) = '1111111111'
            THEN 'PASS step 6: the covered text has the original NIP' ELSE error('FAIL step 6') END
FROM (SELECT xades_verify(xml) AS v FROM signed);

-- the password and key never show up: the signed request holds neither the word 'test' as a password nor key markers
SELECT CASE WHEN xml NOT LIKE '%PRIVATE KEY%' AND xml NOT LIKE '%pkcs12%'
            THEN 'PASS the signed request holds no key material' ELSE error('FAIL key material in the output') END
FROM signed;
