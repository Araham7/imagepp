#pragma once
/* notFound: last middleware, 404 JSON for unknown routes.
   errorHandler: logs unexpected exceptions and hides their details in production. Thrown
   express::HttpError (any status) keeps Express++'s normal JSON body and headers.
   registerErrorMappings: imagepp's own exceptions -> HTTP status (InvalidKeyError -> 400).            */
#include <express/express.hpp>

namespace imagepp::middlewares {

void registerErrorMappings(express::App &app);
void notFound(express::Req req, express::Res res);
void errorHandler(express::Error err, express::Req req, express::Res res, express::Next next);

}  // namespace imagepp::middlewares
