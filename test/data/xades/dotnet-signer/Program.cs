// Signs AuthTokenRequest with the KSeF C# client's SignatureService (copied, MIT), as the client does.
using System.Security.Cryptography.X509Certificates;
using KSeF.Client.Api.Services;
using KSeF.Client.Extensions;
CryptographyConfigInitializer.EnsureInitialized();
string xml = File.ReadAllText(args[0]);
var cert = X509CertificateLoader.LoadPkcs12FromFile(args[1], "test", X509KeyStorageFlags.Exportable);
File.WriteAllText(args[2], SignatureService.Sign(xml, cert));
