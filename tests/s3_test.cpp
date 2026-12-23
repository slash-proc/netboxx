// Amazon S3: Signature Version 4 against the examples in AWS's documentation, and the answers that listings and errors bring.
#include "core/db.hpp"
#include "extras/s3.hpp"
#include "check.hpp"

using namespace nbx;

int main() {
    const std::string access = "AKIAIOSFODNN7EXAMPLE", secret = "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY", empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    const std::string day = "20130524T000000Z";
    // The GET Object example with a Range header is not checked: its signature could not be confirmed from the AWS pages.
    same(sign_v4("/", "max-keys=2&prefix=J", {{"x-amz-date", day}, {"host", "examplebucket.s3.amazonaws.com"}, {"x-amz-content-sha256", empty}}, empty, access, secret, "us-east-1", day),
         std::string("AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20130524/us-east-1/s3/aws4_request, SignedHeaders=host;x-amz-content-sha256;x-amz-date, "
                     "Signature=34b48302e7b5fa45bde8084f4b7868a86f0a534bc59db6670ed5711ef69dc6f7"),
         "ListObjects, headers in any order");

    same(uri_encode("a b/c+~_.-", true), std::string("a%20b/c%2B~_.-"), "encoding keeps slashes");
    same(uri_encode("a b/c", false), std::string("a%20b%2Fc"), "and drops them in queries");
    same(uri_encode("\xc3\xa4", true), std::string("%C3%A4"), "bytes above ASCII");

    const Listing page = parse_listing(R"(<?xml version="1.0"?><ListBucketResult><Name>b</Name><IsTruncated>true</IsTruncated><NextContinuationToken>t1&amp;x</NextContinuationToken>
<Contents><Key>dir/a &amp; b.yaml</Key><LastModified>2026-12-22T01:02:03.000Z</LastModified><Size>12</Size></Contents>
<Contents><Key>x&#10;y&#x41;</Key><Size>0</Size></Contents></ListBucketResult>)");
    same(page.items.size(), 2u, "two objects");
    same(page.items[0].key, std::string("dir/a & b.yaml"), "keys are unescaped");
    same(page.items[0].size, 12u, "sizes");
    same(page.items[1].key, std::string("x\ny" "A"), "numbers as references");
    same(page.items[1].size, 0u, "an empty object");
    same(page.truncated, true, "more pages");
    same(page.next, std::string("t1&x"), "the token for the next one");
    const Listing last = parse_listing("<ListBucketResult><IsTruncated>false</IsTruncated><Contents><Key>a</Key><Size>1</Size></Contents></ListBucketResult>");
    same(last.truncated, false, "the last page");
    same(parse_listing("<ListBucketResult></ListBucketResult>").items.size(), 0u, "an empty bucket");

    for (const std::string bad : {"<ListBucketResult><Contents><Key>a</Key><Size>x</Size></Contents></ListBucketResult>", "<ListBucketResult><Contents><Key>a</Key></Contents>",
                                  "<Error><Code>AccessDenied</Code><Message>Access Denied</Message></Error>"}) {
        bool refused = false;
        try { (void)parse_listing(bad); } catch (const std::runtime_error&) { refused = true; }
        yes(refused, "refused: " + bad);
    }
    same(s3_error(403, "<Error><Code>SignatureDoesNotMatch</Code><Message>The request signature does not match.</Message></Error>"),
         std::string("The bucket's server answered with status 403 (SignatureDoesNotMatch): The request signature does not match."), "the error names what S3 said");
    same(s3_error(500, ""), std::string("The bucket's server answered with status 500."), "an answer without a reason");
    return report();
}
