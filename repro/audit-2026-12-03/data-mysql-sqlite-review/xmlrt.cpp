#include "yeet_foundation_data.h"
#include <cstdio>
using namespace Yeet::Foundation::Data;
int main(){
  const char* ins[] = {"<r><e/><e/></r>", "<r><e>1</e><e>2</e><x/></r>", "<r>a<b/>c</r>", "<r><e/><x/><e/></r>", "<r><![CDATA[a&b<c]]></r>", "<r>&#65;&#x42;</r>","<r><e/><e/><!--x-->t</r>", "<r a=\"1&#10;2\"/>"};
  for (auto in : ins) { try { auto t = XML::parse(in); std::string j = JSON::stringify(t); std::string out;
      try { out = XML::stringify(t); } catch (const Yeet::Core::Exception& e) { out = std::string("THROWS ") + e.what(); }
      for (auto& c : out) if (c=='\n') c=' ';
      printf("%-28s json=%s\n   xml=%s\n", in, j.c_str(), out.c_str()); } catch (const Yeet::Core::Exception& e) { printf("%-28s REFUSED %s\n", in, e.what()); } }
}
