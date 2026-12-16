#!/usr/bin/env bash
# Fetch the official validators, pinned by SHA-256, into build/oracle (make oracle_tools). Needs curl, unzip, Java 17+;
# for the EDI oracles also Maven and Ruby (pinned versions, from Maven Central and rubygems.org).
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/oracle
fetch() { # url file sha256
	if [ ! -f "build/oracle/$2" ] || ! echo "$3  build/oracle/$2" | sha256sum -c --status; then
		curl -fsSL "$1" -o "build/oracle/$2.part"
		echo "$3  build/oracle/$2.part" | sha256sum -c --quiet
		mv "build/oracle/$2.part" "build/oracle/$2"
	fi
}
fetch https://github.com/itplr-kosit/validator/releases/download/v1.6.3/validator-1.6.3-standalone.jar \
	kosit-validator.jar 799e64befca97d4080e03608c80b85dd5a5ecc5f4ae4f35d1116ec2855b9a7c9
fetch https://github.com/itplr-kosit/validator-configuration-xrechnung/releases/download/v2026-08-31/xrechnung-3.0.2-validator-configuration-2026-08-31.zip \
	xrechnung.zip 2530cd107c414511c5d0462ec10f886910395abfca820db82e83d70bf01221a8
fetch https://github.com/itplr-kosit/validator-configuration-bis/releases/download/release-3.0.21/validation-configuration-bis-3.0.21.zip \
	peppol.zip 399395de5f6240a76ccc5751e4ee9dd329e37f5f7cfe4ee5c93188294ce8cd68
fetch https://github.com/ZUGFeRD/mustangproject/releases/download/core-2.27.0/Mustang-CLI-2.27.0.jar \
	mustang.jar 731ec37f62048202ca28b0d05c4e66ec96363acd547ae0c39fec1d979a83bb70
fetch https://software.verapdf.org/releases/1.30/verapdf-greenfield-1.30.4-installer.zip \
	verapdf-installer.zip 04415ef3f149526a3048b9889723e81320ddf013bd891bcc7f0f297f3eadcc23
if [ ! -x build/oracle/verapdf/verapdf ]; then # IzPack unattended install of the CLI only
	rm -rf build/oracle/verapdf-installer && unzip -q build/oracle/verapdf-installer.zip -d build/oracle/verapdf-installer
	cat > build/oracle/verapdf-auto.xml <<XML
<?xml version="1.0" encoding="UTF-8" standalone="no"?>
<AutomatedInstallation langpack="eng">
  <com.izforge.izpack.panels.htmlhello.HTMLHelloPanel id="welcome"/>
  <com.izforge.izpack.panels.target.TargetPanel id="install_dir"><installpath>$PWD/build/oracle/verapdf</installpath></com.izforge.izpack.panels.target.TargetPanel>
  <com.izforge.izpack.panels.packs.PacksPanel id="sdk_pack_select">
    <pack index="0" name="veraPDF GUI" selected="true"/><pack index="1" name="veraPDF Batch files" selected="true"/>
    <pack index="2" name="veraPDF Validation model" selected="false"/><pack index="3" name="veraPDF Documentation" selected="false"/>
    <pack index="4" name="veraPDF Sample Plugins" selected="false"/>
  </com.izforge.izpack.panels.packs.PacksPanel>
  <com.izforge.izpack.panels.install.InstallPanel id="install"/>
  <com.izforge.izpack.panels.finish.FinishPanel id="finish"/>
</AutomatedInstallation>
XML
	java -jar build/oracle/verapdf-installer/*/verapdf-izpack-installer-*.jar build/oracle/verapdf-auto.xml >/dev/null
fi
[ -d build/oracle/xrechnung ] || unzip -q build/oracle/xrechnung.zip -d build/oracle/xrechnung
[ -d build/oracle/peppol ] || unzip -q build/oracle/peppol.zip -d build/oracle/peppol
# EDI (ADR 0006 decision 17): Smooks 2.1.0 with the D96A/D01B schemas (EDIFACT), stupidedi 1.5.2 (X12). Needs Maven, Ruby.
if [ ! -f build/oracle/smooks-edi/classes/oracle/Check.class ]; then
	mvn -q -f scripts/oracle_edi/smooks/pom.xml -Doracle.dir="$PWD/build/oracle/smooks-edi" package \
		dependency:copy-dependencies -DoutputDirectory="$PWD/build/oracle/smooks-edi/lib"
fi
[ -d build/oracle/gems/gems/stupidedi-1.5.2 ] ||
	gem install --no-document --install-dir build/oracle/gems stupidedi -v 1.5.2 >/dev/null
echo "validators ready in build/oracle"
